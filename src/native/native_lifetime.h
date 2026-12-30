#ifndef SUB_NATIVE_LIFETIME_H
#define SUB_NATIVE_LIFETIME_H

#include "sub_compiler.h"
#include <string.h>

/* A conservative escape analysis shared by both direct native emitters.
   An owner and every alias have the same region lifetime. The only values
   allowed to leave that region are numbers. Unknown constructs, shadowing
   and oversized symbol tables fall back to the ordinary arena lifetime. */
typedef enum { LIFE_UNKNOWN, LIFE_NUMBER, LIFE_STRING, LIFE_OWNER, LIFE_ALIAS, LIFE_BORROW } LifeKind;
typedef struct {
    const char *names[64];
    LifeKind kinds[64];
    int count;
} LifeScope;

static LifeKind life_lookup(const LifeScope *s, const char *name) {
    if (name)
        for (int i = 0; i < s->count; ++i)
            if (!strcmp(name, s->names[i])) return s->kinds[i];
    return LIFE_UNKNOWN;
}

static int life_bind(LifeScope *s, const char *name, LifeKind kind) {
    if (!name || kind == LIFE_UNKNOWN || life_lookup(s, name) != LIFE_UNKNOWN ||
        s->count == (int)(sizeof(s->names) / sizeof(s->names[0]))) return 0;
    s->names[s->count] = name;
    s->kinds[s->count++] = kind;
    return 1;
}

static int life_numeric(DataType type) {
    return type == TYPE_INT || type == TYPE_FLOAT || type == TYPE_BOOL;
}

static int life_local_array(const LifeScope *s, const ASTNode *n) {
    if (!n || n->type != AST_IDENTIFIER) return 0;
    LifeKind k = life_lookup(s, n->value);
    return k == LIFE_OWNER || k == LIFE_ALIAS;
}

static LifeKind life_expr(const LifeScope *s, const ASTNode *n) {
    if (!n) return LIFE_UNKNOWN;
    switch (n->type) {
    case AST_LITERAL:
        if (life_numeric(n->data_type)) return LIFE_NUMBER;
        if (n->data_type == TYPE_STRING) return LIFE_STRING;
        break;
    case AST_IDENTIFIER:
        return life_local_array(s, n) ? LIFE_ALIAS : life_lookup(s, n->value);
    case AST_ARRAY_LITERAL:
        for (int i = 0; i < n->child_count; i++)
            if (life_expr(s, n->children[i]) != LIFE_NUMBER) return LIFE_UNKNOWN;
        return LIFE_OWNER;
    case AST_ARRAY_ACCESS:
        if (n->left && n->left->type == AST_IDENTIFIER &&
            (life_local_array(s, n->left) || life_lookup(s, n->left->value) == LIFE_BORROW) &&
            life_expr(s, n->right) == LIFE_NUMBER)
            return LIFE_NUMBER;
        break;
    case AST_BINARY_EXPR: {
        if (!n->value) break;
        LifeKind left = life_expr(s, n->left), right = life_expr(s, n->right);
        if (left == LIFE_STRING && right == LIFE_STRING && !strcmp(n->value, "+"))
            return LIFE_STRING;
        if (left == LIFE_NUMBER && right == LIFE_NUMBER &&
            (!strcmp(n->value, "+") || !strcmp(n->value, "-") ||
             !strcmp(n->value, "*") || !strcmp(n->value, "<") ||
             !strcmp(n->value, ">") || !strcmp(n->value, "==") ||
             !strcmp(n->value, "<=") || !strcmp(n->value, ">=")))
            return LIFE_NUMBER;
        break;
    }
    case AST_CALL_EXPR: {
        if (!n->value || n->child_count != 1) break;
        LifeKind arg = life_expr(s, n->children[0]);
        if (!strcmp(n->value, "len") && (arg == LIFE_STRING || arg == LIFE_ALIAS || arg == LIFE_BORROW))
            return LIFE_NUMBER;
        if (!strcmp(n->value, "str") && arg == LIFE_NUMBER) return LIFE_STRING;
        break;
    }
    default: break;
    }
    return LIFE_UNKNOWN;
}

/* Taken branches must terminate. No branch-local alias can reach a
   continuation, and each sibling starts with the same incoming bindings. */
static int life_returns(LifeScope *s, ASTNode *b, int *owns);

static int life_branch(LifeScope *s, ASTNode *st, int *owns) {
    if (life_expr(s, st->condition) != LIFE_NUMBER ||
        !life_returns(s, st->body, owns)) return 0;
    if (!st->right) return 1;
    if (st->right->type == AST_IF_STMT)
        return st->right->right && life_branch(s, st->right, owns);
    return life_returns(s, st->right, owns);
}

/* A nested loop borrows arrays allocated in enclosing regions. It may
   read them, but growing one could leave its data pointing into released
   storage. Preserve the borrow through every alias in the loop body. */
static int life_block(LifeScope *s, ASTNode *b, int *owns, int iteration);

static int life_range(LifeScope *s, ASTNode *loop, int *owns) {
    ASTNode *range = loop->child_count ? loop->children[0] : NULL;
    if (!range || range->type != AST_RANGE_EXPR ||
        life_expr(s, range->left) != LIFE_NUMBER ||
        (range->right && life_expr(s, range->right) != LIFE_NUMBER)) return 0;
    LifeScope inner = *s;
    for (int i = 0; i < inner.count; ++i)
        if (inner.kinds[i] == LIFE_OWNER || inner.kinds[i] == LIFE_ALIAS)
            inner.kinds[i] = LIFE_BORROW;
    return life_bind(&inner, loop->value, LIFE_NUMBER) &&
           life_block(&inner, loop->body, owns, 1);
}

static int life_returns(LifeScope *s, ASTNode *b, int *owns) {
    return life_block(s, b, owns, 0);
}

static int life_block(LifeScope *s, ASTNode *b, int *owns, int iteration) {
    if (!b) return 0;
    int incoming = s->count;
    ASTNode *st = b->body ? b->body : b->child_count ? b->children[0] : b->left;
    int index = 0;
    for (; st; st = st->next, index++) {
        /* NIR walks children, x64 walks next. Require agreement. */
        if (b->child_count && (index >= b->child_count || b->children[index] != st))
            return 0;
        if (st->type == AST_VAR_DECL || st->type == AST_CONST_DECL) {
            LifeKind k = life_expr(s, st->right);
            /* Never assume a coercion preserves the initializer's lifetime. */
            DataType t = st->data_type;
            if (t != TYPE_UNKNOWN && t != TYPE_AUTO) {
                if (k == LIFE_NUMBER && !life_numeric(t)) return 0;
                if (k == LIFE_STRING && t != TYPE_STRING) return 0;
                if ((k == LIFE_OWNER || k == LIFE_ALIAS || k == LIFE_BORROW) && t != TYPE_ARRAY) return 0;
            }
            if (!life_bind(s, st->value, k)) return 0;
            if (k == LIFE_OWNER || k == LIFE_STRING) *owns = 1;
        } else if (st->type == AST_CALL_EXPR && st->value &&
                   (!strcmp(st->value, "push") || !strcmp(st->value, "append"))) {
            if (st->child_count != 2 || !life_local_array(s, st->children[0]) ||
                life_expr(s, st->children[1]) != LIFE_NUMBER) return 0;
        } else if (st->type == AST_FOR_STMT) {
            if (!life_range(s, st, owns)) return 0;
        } else if (iteration) {
            /* No control transfer can skip cleanup. In particular, reject
               writes to globals, caller storage and loop-external arrays. */
            if (st->type != AST_ASSIGN_STMT || !st->left ||
                st->left->type != AST_IDENTIFIER ||
                (st->value && strcmp(st->value, "=")) ||
                life_lookup(s, st->left->value) != LIFE_NUMBER ||
                life_expr(s, st->right) != LIFE_NUMBER) return 0;
        } else if (st->type == AST_IF_STMT) {
            if (!life_branch(s, st, owns)) return 0;
            if (!st->right) continue;
            s->count = incoming;
            return !st->next && (!b->child_count || index + 1 == b->child_count);
        } else if (st->type == AST_RETURN_STMT) {
            ASTNode *v = st->right ? st->right : st->left ? st->left : st->body;
            if (life_expr(s, v) != LIFE_NUMBER) return 0;
            s->count = incoming;
            return !st->next && (!b->child_count || index + 1 == b->child_count);
        } else return 0;
    }
    return iteration && (!b->child_count || index == b->child_count);
}

static int native_scratch_scope(ASTNode *fn, DataType result) {
    if (!fn || !fn->body || !life_numeric(result)) return 0;
    LifeScope s = {0};
    for (int i = 0; i < fn->child_count; i++) {
        ASTNode *p = fn->children[i];
        if (!p || !life_numeric(p->data_type) || !life_bind(&s, p->value, LIFE_NUMBER))
            return 0;
    }
    int owns = 0;
    return life_returns(&s, fn->body, &owns) && owns;
}
#endif
