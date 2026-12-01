#pragma once

#include <memory>
#include <ostream>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

#include "AST.hpp"
#include "SemanticAnalyzer.hpp"

// ============================================================================
// CodeGenerator.hpp  (Geração de Código: AST tipada -> Bril)
// ----------------------------------------------------------------------------
// Unidade 4 do pipeline:
//   AST (anotada com inferredType) + SemanticAnalyzer --> Código Bril (.bril)
//
// Usa Bril Core + Memory Extension (ptr<int>, alloc, load, store, ptradd, free)
// para representar objetos, herança, atributos e despacho dinâmico no brili.
// ============================================================================

class CodeGenerator {
private:
    std::shared_ptr<ProgramASTNode> astRoot;
    const SemanticAnalyzer& semantic;

    // Buffer principal de saída Bril
    std::ostringstream out;

    // Geradores de nomes únicos para temporários e rótulos
    int tempCounter = 0;
    int labelCounter = 0;

    // Metadados de layout de memória por classe
    struct ClassLayout {
        std::string name;
        std::string parent;
        int classTag = 0;
        // Lista ordenada de atributos (herdados primeiro, depois próprios)
        std::vector<std::pair<std::string, std::string>> attributes;  // {nome, tipoCOOL}
        // Mapa rápido: nomeAtributo -> offset em palavras a partir do início do objeto
        std::unordered_map<std::string, int> attrOffset;
        // Mapa: nomeMetodo -> nome da classe que define a implementação ativa
        std::unordered_map<std::string, std::string> methodImpl;
    };

    std::unordered_map<std::string, ClassLayout> layouts;
    std::vector<std::string> orderedClasses;  // Ordem topológica (Object primeiro)
    std::string currentClassName;

    // Pilha de escopos para variáveis locais e parâmetros (nomeCOOL -> registradorBril)
    struct LocalVar {
        std::string brilReg;
        std::string coolType;
    };
    std::vector<std::unordered_map<std::string, LocalVar>> localScopes;

    // Helpers de emissão e tipos
    std::string newTemp(const std::string& prefix = "t");
    std::string newLabel(const std::string& prefix = "L");
    std::string coolToBrilType(const std::string& coolType, const std::string& contextClass) const;
    std::string resolveCoolType(const std::string& coolType, const std::string& contextClass) const;

    // Escopos locais
    void enterLocalScope();
    void exitLocalScope();
    void addLocal(const std::string& coolName, const std::string& brilReg, const std::string& coolType);
    const LocalVar* lookupLocal(const std::string& coolName) const;

    // Construção de layouts e runtime nativo
    void buildClassLayouts();
    void emitRuntimeHelpers();
    void emitBuiltInMethods();
    void emitClassConstructors();
    void emitUserMethods();
    void emitDispatchers();
    void emitMainEntry();

    // Emissão de expressões (retorna o nome do registrador Bril que contém o resultado)
    std::string emitExpr(const std::shared_ptr<ExprNode>& expr);
    std::string emitStringLiteral(const std::string& value);
    std::string emitDefaultValue(const std::string& coolType);

    // Em CodeGenerator.hpp (seção private)
   int inheritanceDistance(const std::string& childClass, const std::string& targetAncestor) const;
   std::string boxValueIfNeeded(const std::string& valReg, const std::string& fromCoolType,
                             const std::string& toCoolType);

public:
    CodeGenerator(std::shared_ptr<ProgramASTNode> ast, const SemanticAnalyzer& sem)
        : astRoot(std::move(ast)), semantic(sem) {}

    // Gera todo o código Bril e retorna como string
    std::string generate();
};
