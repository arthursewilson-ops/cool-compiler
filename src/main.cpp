#include <fstream>
#include <iostream>
#include <memory>
#include <sstream>
#include <string>

#include "AST.hpp"
#include "CodeGenerator.hpp"
#include "Lexer.hpp"
#include "Parser.hpp"
#include "SemanticAnalyzer.hpp"
#include "Token.hpp"

// ============================================================================
// main.cpp  (Driver do compilador)
// ----------------------------------------------------------------------------
//
//   texto --[Lexer]--> Token --[Parser]--> AST --[SemanticAnalyzer]--> AST tipada --[CodeGenerator]--> Bril
//
// Uso:
//   coolc <arquivo.cl>              analisa (léxico + sintático + semântico)
//   coolc --tokens <arquivo.cl>     mostra só os tokens (fase 1)
//   coolc --ast <arquivo.cl>        mostra a árvore sintática abstrata
//   coolc --trace <arquivo.cl>      mostra a análise semântica passo a passo
//   coolc --bril <arquivo.cl>       gera o código intermediário Bril no stdout
//   coolc -o <saida.bril> <arq.cl>  salva o código Bril gerado em arquivo
//   coolc --help
// ============================================================================

namespace {

void usage(const char* prog) {
    std::cout << "Uso: " << prog << " [--tokens|--ast|--trace|--bril|-o <saida>|--help] <arquivo.cl>\n\n"
              << "  (sem flags)  analisa o programa completo e reporta erros\n"
              << "  --tokens     imprime apenas a lista de tokens (análise léxica)\n"
              << "  --ast        imprime a árvore sintática abstrata\n"
              << "  --trace      mostra a tabela de símbolos e o tipo inferido de\n"
              << "               cada atributo/método durante a análise semântica\n"
              << "  --bril       emite apenas o código Bril gerado na saída padrão\n"
              << "  -o <arquivo> grava o código Bril gerado no arquivo especificado\n"
              << "  --help       esta mensagem\n";
}

bool readFile(const std::string& path, std::string& out) {
    std::ifstream arquivo(path);
    if (!arquivo.is_open()) {
        std::cerr << "Erro ao abrir o arquivo: " << path << "\n";
        return false;
    }
    std::stringstream buffer;
    buffer << arquivo.rdbuf();
    out = buffer.str();
    return true;
}

bool writeFile(const std::string& path, const std::string& content) {
    std::ofstream arquivo(path);
    if (!arquivo.is_open()) {
        std::cerr << "Erro ao criar arquivo de saída: " << path << "\n";
        return false;
    }
    arquivo << content;
    return true;
}

// Fase 1 isolada: mostra o que o lexer produz, sem parser.
bool printTokens(const std::string& source) {
    Lexer lexer(source);
    bool hadError = false;
    std::cout << "--- Tokens Extraídos ---\n";
    while (true) {
        Token token = lexer.nextToken();
        std::cout << "Linha " << token.line << " | Tipo: " << tokenTypeName(token.type)
                  << " | Lexema: \"" << token.lexeme << "\"\n";
        if (token.type == TokenType::ERROR) hadError = true;
        if (token.type == TokenType::END_OF_FILE) break;
    }
    return !hadError;
}

}  // namespace

int main(int argc, char* argv[]) {
    bool tokensOnly = false;
    bool printAst = false;
    bool trace = false;
    bool emitBril = false;
    std::string caminhoArquivo;
    std::string arquivoSaida;

    // 1. Interpretação dos argumentos de linha de comando
    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--help" || arg == "-h") {
            usage(argv[0]);
            return 0;
        }
        if (arg == "--tokens") {
            tokensOnly = true;
        } else if (arg == "--ast") {
            printAst = true;
        } else if (arg == "--trace") {
            trace = true;
        } else if (arg == "--bril") {
            emitBril = true;
        } else if (arg == "-o") {
            if (i + 1 >= argc) {
                std::cerr << "Erro: Esperado caminho do arquivo após '-o'.\n";
                return 1;
            }
            arquivoSaida = argv[++i];
        } else if (!arg.empty() && arg[0] == '-') {
            std::cerr << "Opção desconhecida: " << arg << "\n";
            usage(argv[0]);
            return 1;
        } else {
            caminhoArquivo = arg;
        }
    }

    if (caminhoArquivo.empty()) {
        std::cerr << "Erro: Nenhum arquivo de entrada fornecido.\n";
        usage(argv[0]);
        return 1;
    }

    // 2. Lê o arquivo inteiro para um buffer
    std::string conteudo;
    if (!readFile(caminhoArquivo, conteudo)) {
        return 1;
    }

    // 3. Fase 1 — análise léxica isolada
    if (tokensOnly) {
        return printTokens(conteudo) ? 0 : 1;
    }

    // 4. Fase 2 — análise sintática: Lexer -> Parser -> AST
    Lexer lexer(conteudo);
    Parser parser(lexer);
    std::shared_ptr<ProgramASTNode> ast = parser.parse();

    if (!parser.valid() || !ast) {
        std::cerr << "Análise sintática concluída com erros. Verifique as mensagens acima.\n";
        return 1;
    }

    // Quando --bril está ativo, evitamos sujar o stdout com mensagens de status
    // para que o pipe `./coolc --bril prog.cl | bril2json | brili` funcione limpo.
    if (!emitBril) {
        std::cout << "Análise sintática concluída com sucesso. Nenhum erro encontrado.\n";
    }

    if (printAst) {
        ast->print();
    }

    // Garante que as mensagens de sucesso (stdout) apareçam antes dos erros
    // semânticos (stderr) quando os dois fluxos são redirecionados juntos.
    std::cout.flush();

    // 5. Fase 3 — análise semântica: AST -> verificação e anotação de tipos
    SemanticAnalyzer semantic(ast, trace);
    bool semResult = semantic.analyze();

    if (trace) {
        semantic.printSummary();
    }

    if (!semResult) {
        if (!emitBril) {
            std::cout << "Análise semântica concluída com erros. Verifique as mensagens acima.\n";
        }
        return 1;
    }

    if (!emitBril) {
        std::cout << "Análise semântica concluída com sucesso. Nenhum erro encontrado.\n";
    }

    // 6. Fase 4 — geração de código: AST tipada -> Bril
    if (emitBril || !arquivoSaida.empty()) {
        CodeGenerator codegen(ast, semantic);
        std::string brilCode = codegen.generate();

        if (emitBril) {
            std::cout << brilCode;
        }
        if (!arquivoSaida.empty()) {
            if (!writeFile(arquivoSaida, brilCode)) {
                return 1;
            }
            if (!emitBril) {
                std::cout << "Código Bril gerado com sucesso em: " << arquivoSaida << "\n";
            }
        }
    }

    return 0;
}
