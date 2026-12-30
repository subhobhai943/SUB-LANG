#ifndef SUB_NATIVE_LIFETIME_H
#define SUB_NATIVE_LIFETIME_H

#include "sub_compiler.h"
#include "codegen_infer.h"
#include <string.h>

/* Both direct emitters use the same conservative escape analysis. Function
   entry and each allocating loop start a region. Copying a reference preserves
   its owner's depth, so aliases of outer containers remain read-only inside
   a loop. Only numbers may leave the function or update a loop accumulator. */
typedef enum { LIFE_UNKNOWN, LIFE_NUMBER, LIFE_STRING, LIFE_ARRAY, LIFE_OBJECT } LifeKind;

typedef struct {
    LifeKind kind;
    int depth;
    const ASTNode *shape;  /* construction site, shared by aliases */
} LifeValue;

typedef struct {
    const char *name;
    LifeValue value;
} LifeBinding;

typedef struct {
    const ASTNode *owner;
    LifeBinding field;
} LifeField;

/* Markers restore lexical bindings without copying tables on every branch.
   Reaching either analysis limit just disables reclamation for the function. */
typedef struct {
    int names, fields, depth;
} LifeMark;

/* Save marks only for loops that actually allocate, even when a function
   also contains hot scalar-only loops. No AST nodes are mutated. */
typedef struct {
    const ASTNode *loops[64];
    int count;
} LifePlan;

static int life_loop_allocates(const LifePlan *plan, const ASTNode *loop) {
    for (int i = 0; i < plan->count; ++i)
        if (plan->loops[i] == loop) return 1;
    return 0;
}

typedef LifeValue (*LifeOuterLookup)(void *ctx, const char *name);

typedef struct {
    LifeBinding names[64];
    LifeField fields[128];
    ASTNode *const *classes;
    int nclasses;
    LifeMark mark;
    LifePlan *plan;
    LifeOuterLookup outer_lookup;
    void *outer_ctx;
    int allocations;
} LifeScope;

static int life_numeric(DataType type) {
    return type == TYPE_INT || type == TYPE_FLOAT || type == TYPE_BOOL;
}

/* A negative depth belongs to the caller or a surrounding scope. No
   writable region can match it, even after copying a reference to a local. */
static LifeValue life_borrow(DataType type, DataType elem) {
    if (life_numeric(type)) return (LifeValue){LIFE_NUMBER, 0, NULL};
    if (type == TYPE_STRING) return (LifeValue){LIFE_STRING, -1, NULL};
    if (type == TYPE_ARRAY && life_numeric(elem)) return (LifeValue){LIFE_ARRAY, -1, NULL};
    return (LifeValue){0};
}

static LifeValue life_lookup(const LifeScope *s, const char *name) {
    if (!name) return (LifeValue){0};
    for (int i = 0; i < s->mark.names; ++i)
        if (!strcmp(name, s->names[i].name)) return s->names[i].value;
    if (s->outer_lookup) return s->outer_lookup(s->outer_ctx, name);
    return (LifeValue){0};
}

static int life_bind(LifeScope *s, const char *name, LifeValue value) {
    if (!name || !value.kind || life_lookup(s, name).kind ||
        s->mark.names == (int)(sizeof(s->names) / sizeof(s->names[0]))) return 0;
    s->names[s->mark.names++] = (LifeBinding){name, value};
    return 1;
}

static int life_matches(DataType type, LifeKind kind) {
    if (type == TYPE_UNKNOWN || type == TYPE_AUTO) return 1;
    return (kind == LIFE_NUMBER && life_numeric(type)) ||
           (kind == LIFE_STRING && type == TYPE_STRING) ||
           (kind == LIFE_ARRAY && type == TYPE_ARRAY) ||
           (kind == LIFE_OBJECT && type == TYPE_OBJECT);
}

static LifeValue life_field(const LifeScope *s, const ASTNode *owner, const char *key) {
    if (owner && key)
        for (int i = 0; i < s->mark.fields; ++i)
            if (s->fields[i].owner == owner && !strcmp(s->fields[i].field.name, key))
                return s->fields[i].field.value;
    return (LifeValue){0};
}

static LifeValue life_expr(LifeScope *s, const ASTNode *n);

/* Class resolution must agree with the corresponding construction site. */
static ASTNode *native_find_class(ASTNode *const *classes, int count, const char *name) {
    if (!name) return NULL;
    for (int i = 0; i < count; ++i)
        if (classes[i]->value && !strcmp(classes[i]->value, name)) return classes[i];
    return NULL;
}

static const ASTNode *life_first(const ASTNode *b) {
    return b->body ? b->body : b->child_count ? b->children[0] : b->left;
}

static int life_add_field(LifeScope *s, const ASTNode *site, const ASTNode *pair) {
    if (!pair || !pair->value || life_field(s, site, pair->value).kind) return 0;
    LifeValue value = life_expr(s, pair->right);
    /* Nested literals can consume field slots while evaluating a value. */
    if (!value.kind || s->mark.fields == (int)(sizeof(s->fields) / sizeof(s->fields[0])))
        return 0;
    s->fields[s->mark.fields++] = (LifeField){site, {pair->value, value}};
    return 1;
}

static LifeValue life_object(LifeScope *s, const ASTNode *n) {
    if (n->type == AST_OBJECT_LITERAL) {
        for (int i = 0; i < n->child_count; i++) {
            const ASTNode *pair = n->children[i];
            if (!pair || pair->type != AST_VAR_DECL || !life_add_field(s, n, pair))
                return (LifeValue){0};
        }
    } else {
        /* Class field expressions execute at construction, so only literal
           defaults are known to be independent of the enclosing scope. */
        const ASTNode *cls = native_find_class(s->classes, s->nclasses, n->left->value);
        if (!cls || !cls->body) return (LifeValue){0};
        for (const ASTNode *f = life_first(cls->body); f; f = f->next) {
            if ((f->type != AST_VAR_DECL && f->type != AST_CONST_DECL) ||
                !f->right || f->right->type != AST_LITERAL || !life_add_field(s, n, f))
                return (LifeValue){0};
        }
    }
    s->allocations++;
    return (LifeValue){LIFE_OBJECT, s->mark.depth, n};
}

/* Validate the actual storage location. A local name can refer to a
   container owned by an outer loop, including through an object field. */
static LifeValue life_access(LifeScope *s, const ASTNode *n, int writing) {
    LifeValue base = life_expr(s, n->left);
    if (!base.kind || (writing && base.depth != s->mark.depth)) return (LifeValue){0};
    if (n->type == AST_MEMBER_ACCESS) {
        if (!n->value || !strcmp(n->value, "new")) return (LifeValue){0};
        if (!strcmp(n->value, "length")) {
            if (writing || base.kind == LIFE_NUMBER) return (LifeValue){0};
            return (LifeValue){LIFE_NUMBER, 0, NULL};
        }
        return life_field(s, base.shape, n->value);
    }
    if (!writing && base.kind == LIFE_STRING && life_expr(s, n->right).kind == LIFE_NUMBER)
        return (LifeValue){LIFE_STRING, -1, NULL};
    if (base.kind == LIFE_ARRAY && life_expr(s, n->right).kind == LIFE_NUMBER)
        return (LifeValue){LIFE_NUMBER, 0, NULL};
    if (base.kind == LIFE_OBJECT && n->right && n->right->type == AST_LITERAL &&
        n->right->data_type == TYPE_STRING)
        return life_field(s, base.shape, n->right->value);
    return (LifeValue){0};
}

static LifeValue life_expr(LifeScope *s, const ASTNode *n) {
    const LifeValue number = {LIFE_NUMBER, 0, NULL};
    const LifeValue string = {LIFE_STRING, s->mark.depth, NULL};
    if (!n) return (LifeValue){0};
    switch (n->type) {
    case AST_LITERAL:
        if (life_numeric(n->data_type)) return number;
        if (n->data_type == TYPE_STRING) return string;
        break;
    case AST_IDENTIFIER:
        return life_lookup(s, n->value);
    case AST_ARRAY_LITERAL:
        for (int i = 0; i < n->child_count; i++)
            if (life_expr(s, n->children[i]).kind != LIFE_NUMBER) return (LifeValue){0};
        s->allocations++;
        return (LifeValue){LIFE_ARRAY, s->mark.depth, NULL};
    case AST_OBJECT_LITERAL:
        return life_object(s, n);
    case AST_MEMBER_ACCESS:
        if (n->value && !strcmp(n->value, "new") && n->left && n->left->type == AST_IDENTIFIER)
            return life_object(s, n);
        return life_access(s, n, 0);
    case AST_ARRAY_ACCESS:
        return life_access(s, n, 0);
    case AST_UNARY_EXPR: {
        const ASTNode *operand = n->left ? n->left : n->right;
        if (!n->value || !operand) break;
        if (!strcmp(n->value, "++") || !strcmp(n->value, "--")) {
            if (operand->type == AST_IDENTIFIER && life_lookup(s, operand->value).kind == LIFE_NUMBER)
                return number;
        } else if ((!strcmp(n->value, "-") || !strcmp(n->value, "+") ||
                    !strcmp(n->value, "!") || !strcmp(n->value, "not")) &&
                   life_expr(s, operand).kind == LIFE_NUMBER) return number;
        break;
    }
    case AST_BINARY_EXPR: {
        if (!n->value) break;
        LifeKind left = life_expr(s, n->left).kind;
        LifeKind right = life_expr(s, n->right).kind;
        if (left == LIFE_STRING && right == LIFE_STRING && !strcmp(n->value, "+")) {
            s->allocations++;
            return string;
        }
        if (left == LIFE_NUMBER && right == LIFE_NUMBER &&
            (!strcmp(n->value, "+") || !strcmp(n->value, "-") ||
             !strcmp(n->value, "*") || !strcmp(n->value, "<") ||
             !strcmp(n->value, "%") || !strcmp(n->value, "/") ||
             !strcmp(n->value, "!=") || !strcmp(n->value, "&&") || !strcmp(n->value, "||") ||
             !strcmp(n->value, ">") || !strcmp(n->value, "==") ||
             !strcmp(n->value, "<=") || !strcmp(n->value, ">=")))
            return number;
        break;
    }
    case AST_CALL_EXPR: {
        if (!n->value) break;
        if (!strcmp(n->value, "char_at") && n->child_count == 2 &&
            life_expr(s, n->children[0]).kind == LIFE_STRING &&
            life_expr(s, n->children[1]).kind == LIFE_NUMBER)
            return (LifeValue){LIFE_STRING, -1, NULL};
        if (n->child_count != 1) break;
        LifeKind arg = life_expr(s, n->children[0]).kind;
        if (!strcmp(n->value, "len") &&
            (arg == LIFE_STRING || arg == LIFE_ARRAY || arg == LIFE_OBJECT)) return number;
        if (!strcmp(n->value, "str") && arg == LIFE_NUMBER) {
            s->allocations++;
            return string;
        }
        break;
    }
    default: break;
    }
    return (LifeValue){0};
}

static int life_assign(LifeScope *s, const ASTNode *st) {
    const ASTNode *target = st->left;
    if (!target) return 0;
    const char *op = st->value ? st->value : "=";
    LifeKind value = life_expr(s, st->right).kind;
    if (target->type == AST_IDENTIFIER)
        return value == LIFE_NUMBER && life_lookup(s, target->value).kind == LIFE_NUMBER &&
               (!strcmp(op, "=") || !strcmp(op, "+=") || !strcmp(op, "-=") || !strcmp(op, "*="));
    if (strcmp(op, "=")) return 0;
    if (target->type != AST_ARRAY_ACCESS && target->type != AST_MEMBER_ACCESS) return 0;
    /* Preserve the shape and reference identity of container fields. */
    return (value == LIFE_NUMBER || value == LIFE_STRING) &&
           life_access(s, target, 1).kind == value;
}

/* A validated block either falls through or transfers control. Both
   branches preserve the type and owner of every incoming binding, so
   only branch-local names and fields need to be dropped at a join. */
typedef enum { LIFE_INVALID, LIFE_NEXT, LIFE_STOP } LifeFlow;

static LifeFlow life_block(LifeScope *s, const ASTNode *b);

static LifeFlow life_branch(LifeScope *s, const ASTNode *st) {
    if (life_expr(s, st->condition).kind != LIFE_NUMBER) return LIFE_INVALID;
    LifeFlow yes = life_block(s, st->body);
    if (!yes) return LIFE_INVALID;
    if (!st->right) return LIFE_NEXT;
    LifeFlow no = st->right->type == AST_IF_STMT ? life_branch(s, st->right)
                                                  : life_block(s, st->right);
    if (!no) return LIFE_INVALID;
    return yes == LIFE_STOP && no == LIFE_STOP ? LIFE_STOP : LIFE_NEXT;
}

static int life_loop(LifeScope *s, const ASTNode *loop) {
    LifeMark incoming = s->mark;
    int before = s->allocations;
    if (loop->type == AST_FOR_STMT) {
        const ASTNode *range = loop->child_count ? loop->children[0] : NULL;
        LifeValue item = {LIFE_NUMBER, 0, NULL};
        if (range && range->type == AST_RANGE_EXPR) {
            if (life_expr(s, range->left).kind != LIFE_NUMBER ||
                (range->right && life_expr(s, range->right).kind != LIFE_NUMBER)) return 0;
        } else {
            LifeValue collection = life_expr(s, loop->condition);
            if (collection.kind == LIFE_STRING) item = (LifeValue){LIFE_STRING, -1, NULL};
            else if (collection.kind != LIFE_ARRAY) return 0;
        }
        /* Evaluate the bounds or iterable once, outside the iteration. */
        before = s->allocations;
        if (!life_bind(s, loop->value, item)) return 0;
    } else if (life_expr(s, loop->condition).kind != LIFE_NUMBER) return 0;
    s->mark.depth++;
    if (!life_block(s, loop->body)) return 0;
    if (s->allocations != before) {
        LifePlan *plan = s->plan;
        if (plan->count == (int)(sizeof(plan->loops) / sizeof(plan->loops[0]))) return 0;
        plan->loops[plan->count++] = loop;
    }
    s->mark = incoming;
    return 1;
}

static LifeFlow life_block(LifeScope *s, const ASTNode *b) {
    if (!b) return LIFE_INVALID;
    LifeMark incoming = s->mark;
    LifeFlow flow = LIFE_NEXT;
    const ASTNode *st = life_first(b);
    int index = 0;
    for (; st; st = st->next, index++) {
        /* NIR walks children, x64 walks next. Require agreement. */
        if (flow != LIFE_NEXT ||
            (b->child_count && (index >= b->child_count || b->children[index] != st)))
            return LIFE_INVALID;
        if (st->type == AST_VAR_DECL || st->type == AST_CONST_DECL) {
            LifeValue value = life_expr(s, st->right);
            if (!life_matches(st->data_type, value.kind) || !life_bind(s, st->value, value))
                return LIFE_INVALID;
        } else if (st->type == AST_CALL_EXPR && is_print_builtin(st->value)) {
            /* Builtin output consumes its arguments synchronously. Formatting
               scalars and containers can allocate temporary strings. */
            for (int i = 0; i < st->child_count; i++) {
                LifeValue arg = life_expr(s, st->children[i]);
                if (!arg.kind) return LIFE_INVALID;
                if (arg.kind != LIFE_STRING) s->allocations++;
            }
        } else if (st->type == AST_CALL_EXPR && st->value &&
                   (!strcmp(st->value, "push") || !strcmp(st->value, "append"))) {
            if (st->child_count != 2) return LIFE_INVALID;
            LifeValue array = life_expr(s, st->children[0]);
            if (array.kind != LIFE_ARRAY || array.depth != s->mark.depth ||
                life_expr(s, st->children[1]).kind != LIFE_NUMBER) return LIFE_INVALID;
        } else if (st->type == AST_FOR_STMT || st->type == AST_WHILE_STMT ||
                   st->type == AST_DO_WHILE_STMT) {
            if (!life_loop(s, st)) return LIFE_INVALID;
        } else if (st->type == AST_ASSIGN_STMT) {
            if (!life_assign(s, st)) return LIFE_INVALID;
        } else if (st->type == AST_UNARY_EXPR) {
            if (life_expr(s, st).kind != LIFE_NUMBER) return LIFE_INVALID;
        } else if (st->type == AST_IF_STMT) {
            flow = life_branch(s, st);
        } else if (st->type == AST_BREAK_STMT || st->type == AST_CONTINUE_STMT) {
            if (!s->mark.depth) return LIFE_INVALID;
            flow = LIFE_STOP;
        } else if (st->type == AST_RETURN_STMT) {
            /* Only a whole-function region has a cleanup at return. */
            if (s->outer_lookup) return LIFE_INVALID;
            const ASTNode *v = st->right ? st->right : st->left ? st->left : st->body;
            if (v && life_expr(s, v).kind != LIFE_NUMBER) return LIFE_INVALID;
            flow = LIFE_STOP;
        } else return LIFE_INVALID;
    }
    s->mark = incoming;
    return b->child_count && index != b->child_count ? LIFE_INVALID : flow;
}

/* A loop can qualify even if its enclosing function returns a reference
   or calls unknown code elsewhere. Commit the plan only after checking the
   entire loop, including any nested loops that borrow its local objects. */
static int native_scratch_loop(const ASTNode *loop, ASTNode *const *classes,
                               int nclasses, LifePlan *plan, LifeOuterLookup outer_lookup,
                               void *outer_ctx) {
    LifePlan candidate = {0};
    LifeScope s = {0};
    s.plan = &candidate;
    s.classes = classes;
    s.nclasses = nclasses;
    s.outer_lookup = outer_lookup;
    s.outer_ctx = outer_ctx;
    if (!life_loop(&s, loop) || !candidate.count) return 0;
    *plan = candidate;
    return 1;
}

static LifeFlow native_scratch_scope(const ASTNode *fn, DataType result,
                                     ASTNode *const *classes, int nclasses, LifePlan *plan) {
    plan->count = 0;
    if (!fn || !fn->body || !life_numeric(result)) return LIFE_INVALID;
    LifeScope s = {0};
    LifePlan candidate = {0};
    s.plan = &candidate;
    s.classes = classes;
    s.nclasses = nclasses;
    for (int i = 0; i < fn->child_count; i++) {
        const ASTNode *p = fn->children[i];
        if (!p || !life_bind(&s, p->value, life_borrow(p->data_type, p->elem_type)))
            return LIFE_INVALID;
    }
    LifeFlow flow = life_block(&s, fn->body);
    if (!flow || !s.allocations) return LIFE_INVALID;
    *plan = candidate;
    return flow;
}
#endif
