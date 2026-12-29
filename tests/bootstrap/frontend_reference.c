/* Stable, length-prefixed dumps from the actual stage-zero frontend. */
#include "sub_compiler.h"
#include "module.h"

#define NODE(name) [AST_##name] = #name
static const char *const kinds[] = {
    NODE(PROGRAM),
    NODE(VAR_DECL),
    NODE(CONST_DECL),
    NODE(FUNCTION_DECL),
    NODE(ARROW_FUNCTION),
    NODE(CLASS_DECL),
    NODE(IF_STMT),
    NODE(FOR_STMT),
    NODE(WHILE_STMT),
    NODE(DO_WHILE_STMT),
    NODE(TRY_STMT),
    NODE(CATCH_CLAUSE),
    NODE(FINALLY_CLAUSE),
    NODE(THROW_STMT),
    NODE(RETURN_STMT),
    NODE(BREAK_STMT),
    NODE(CONTINUE_STMT),
    NODE(ASSIGN_STMT),
    NODE(CALL_EXPR),
    NODE(BINARY_EXPR),
    NODE(UNARY_EXPR),
    NODE(TERNARY_EXPR),
    NODE(IDENTIFIER),
    NODE(LITERAL),
    NODE(BLOCK),
    NODE(UI_COMPONENT),
    NODE(UI_WINDOW),
    NODE(UI_LABEL),
    NODE(UI_BUTTON),
    NODE(UI_INPUT),
    NODE(EMBED_CODE),
    NODE(EMBED_CPP),
    NODE(EMBED_C),
    NODE(ARRAY_LITERAL),
    NODE(OBJECT_LITERAL),
    NODE(MEMBER_ACCESS),
    NODE(ARRAY_ACCESS),
    NODE(NEW_EXPR),
    NODE(RANGE_EXPR),
    NODE(ARRAY_ITERATION),
    NODE(PARAM_DECL),
    NODE(SWITCH_STMT),
    NODE(CASE_CLAUSE),
    NODE(DEFAULT_CLAUSE),
    NODE(WHY_EXPR),
    NODE(TX_STMT),
    NODE(FFI_DECL),
};
#undef NODE

static const char *type_name(DataType type) {
    switch (type) {
        case TYPE_INT: return "int";
        case TYPE_FLOAT: return "float";
        case TYPE_STRING: return "string";
        case TYPE_BOOL: return "bool";
        case TYPE_NULL: return "null";
        case TYPE_VOID: return "void";
        case TYPE_AUTO: return "auto";
        case TYPE_ARRAY: return "array";
        case TYPE_OBJECT: return "object";
        default: return "";
    }
}

static void dump_node(const ASTNode *n, const char *edge) {
    if (!n) return;
    const char *value = n->value ? n->value : "";
    printf("%s %s %d %d %s %zu:%s\n", edge, kinds[n->type], n->line,
           n->column, type_name(n->data_type), strlen(value), value);
    dump_node(n->condition, "condition");
    dump_node(n->left, "left");
    dump_node(n->right, "right");
    for (int i = 0; i < n->child_count; i++) dump_node(n->children[i], "child");
    /* Blocks and programs also link the same statements through body/next. */
    if (n->type != AST_PROGRAM && n->type != AST_BLOCK) dump_node(n->body, "body");
    if (n->type == AST_CATCH_CLAUSE) dump_node(n->next, "follow");
    puts(".");
}

int main(int argc, char **argv) {
    if (argc != 3) return 2;
    FILE *file = fopen(argv[2], "rb");
    if (!file || fseek(file, 0, SEEK_END)) return 2;
    long size = ftell(file);
    if (size < 0 || fseek(file, 0, SEEK_SET)) return 2;
    char *source = malloc((size_t)size + 1);
    if (!source || fread(source, 1, size, file) != (size_t)size) return 2;
    fclose(file);
    source[size] = 0;
    int count = 0;
    Token *tokens = lexer_tokenize(source, &count);
    int ok = 1;
    if (strcmp(argv[1], "tokens") != 0) {
        module_set_source(argv[2]);
        ASTNode *root = parser_parse(tokens, count);
        if (!root) return 1;
        if (strcmp(argv[1], "ast") == 0) dump_node(root, "root");
        else ok = semantic_analyze(root);
        parser_free_ast(root);
    } else for (int i = 0; i < count; i++) {
        Token t = tokens[i];
        const char *value = t.value ? t.value : "";
        printf("%d %d %s %zu:%s\n", t.line, t.column, token_type_to_string(t.type),
               strlen(value), value);
    }
    lexer_free_tokens(tokens, count);
    free(source);
    return !ok || lexer_last_error_count() != 0;
}
