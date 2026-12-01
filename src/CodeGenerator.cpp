#include "CodeGenerator.hpp"

#include <algorithm>
#include <queue>

std::string CodeGenerator::newTemp(const std::string& prefix) {
    return prefix + std::to_string(tempCounter++);
}

std::string CodeGenerator::newLabel(const std::string& prefix) {
    return "." + prefix + "_" + std::to_string(labelCounter++);
}

std::string CodeGenerator::resolveCoolType(const std::string& coolType,
                                           const std::string& contextClass) const {
    return (coolType == "SELF_TYPE") ? contextClass : coolType;
}

std::string CodeGenerator::coolToBrilType(const std::string& coolType,
                                          const std::string& contextClass) const {
    std::string resolved = resolveCoolType(coolType, contextClass);
    if (resolved == "Int") return "int";
    if (resolved == "Bool") return "bool";
    // Object, IO, String e todas as classes do usuário são ponteiros na heap
    return "ptr<int>";
}

void CodeGenerator::enterLocalScope() { localScopes.push_back({}); }

void CodeGenerator::exitLocalScope() {
    if (!localScopes.empty()) localScopes.pop_back();
}

void CodeGenerator::addLocal(const std::string& coolName, const std::string& brilReg,
                             const std::string& coolType) {
    if (!localScopes.empty()) {
        localScopes.back()[coolName] = LocalVar{brilReg, coolType};
    }
}

const CodeGenerator::LocalVar* CodeGenerator::lookupLocal(const std::string& coolName) const {
    for (auto it = localScopes.rbegin(); it != localScopes.rend(); ++it) {
        auto found = it->find(coolName);
        if (found != it->end()) return &found->second;
    }
    return nullptr;
}

// ============================================================================
// 1. CÁLCULO DE LAYOUT DE MEMÓRIA E VTABLE POR CLASSE (ORDEM TOPOLÓGICA)
// ============================================================================
void CodeGenerator::buildClassLayouts() {
    const auto& classTable = semantic.getClassTable();
    const auto& classAttrs = semantic.getClassAttributes();
    const auto& classMethods = semantic.getClassMethods();

    // Monta árvore Pai -> Filhos para percorrer em BFS a partir de Object
    std::unordered_map<std::string, std::vector<std::string>> children;
    for (const auto& [name, cls] : classTable) {
        if (name != "Object") {
            children[cls->parent].push_back(name);
        }
    }
    for (auto& [p, list] : children) {
        std::sort(list.begin(), list.end());
    }

    std::queue<std::string> q;
    q.push("Object");
    int nextTag = 0;

    while (!q.empty()) {
        std::string clsName = q.front();
        q.pop();
        orderedClasses.push_back(clsName);

        const auto& clsNode = classTable.at(clsName);
        ClassLayout layout;
        layout.name = clsName;
        layout.parent = clsNode->parent;
        layout.classTag = nextTag++;

        // Herda layout (offsets de atributos e métodos) da classe pai
        if (!layout.parent.empty() && layouts.count(layout.parent)) {
            const auto& parentLayout = layouts.at(layout.parent);
            layout.attributes = parentLayout.attributes;
            layout.attrOffset = parentLayout.attrOffset;
            layout.methodImpl = parentLayout.methodImpl;
        }

        // Adiciona os atributos próprios da classe após os herdados
        // Offset 0 = classTag, Offset 1 = size, Offset 2+ = atributos
        if (classAttrs.count(clsName)) {
            // Preserva a ordem de declaração na AST para previsibilidade
            for (const auto& feat : clsNode->features) {
                if (!feat->isMethod) {
                    int offset = 2 + static_cast<int>(layout.attributes.size());
                    layout.attributes.push_back({feat->name, feat->returnType});
                    layout.attrOffset[feat->name] = offset;
                }
            }
        }

        // Registra ou sobrescreve os métodos definidos nesta classe
        if (classMethods.count(clsName)) {
            for (const auto& [mName, mSym] : classMethods.at(clsName)) {
                layout.methodImpl[mName] = clsName;
            }
        }

        layouts[clsName] = std::move(layout);

        for (const auto& child : children[clsName]) {
            q.push(child);
        }
    }
}

// ============================================================================
// 2. FUNÇÕES AUXILIARES DE RUNTIME (STRINGS E ABORT)
// ============================================================================
void CodeGenerator::emitRuntimeHelpers() {
    // Helper para imprimir uma string armazenada como ptr<int> [len, c0, c1, ...]
    out << "@_rt_print_string(s: ptr<int>) {\n"
        << "  len: int = load s;\n"
        << "  i: int = const 0;\n"
        << "  one: int = const 1;\n"
        << ".loop:\n"
        << "  cond: bool = lt i len;\n"
        << "  br cond .body .done;\n"
        << ".body:\n"
        << "  idx: int = add i one;\n"
        << "  elem_ptr: ptr<int> = ptradd s idx;\n"
        << "  ch_code: int = load elem_ptr;\n"
        << "  ch: char = int2char ch_code;\n"
        << "  print ch;\n"
        << "  i: int = add i one;\n"
        << "  jmp .loop;\n"
        << ".done:\n"
        << "  ret;\n"
        << "}\n\n";

    // Helper para criar string vazia ""
    out << "@_rt_empty_string(): ptr<int> {\n"
        << "  one: int = const 1;\n"
        << "  zero: int = const 0;\n"
        << "  p: ptr<int> = alloc one;\n"
        << "  store p zero;\n"
        << "  ret p;\n"
        << "}\n\n";
}

// ============================================================================
// 3. MÉTODOS NATIVOS DAS CLASSES BÁSICAS (Object, IO, String)
// ============================================================================
void CodeGenerator::emitBuiltInMethods() {
    // Object.abort() : Object
    out << "@Object_abort(self: ptr<int>): ptr<int> {\n"
        << "  zero: int = const 0;\n"
        << "  div_zero: int = div zero zero;\n"  // Encerra execução no brili
        << "  ret self;\n"
        << "}\n\n";

    // Object.type_name() : String
    out << "@Object_type_name(self: ptr<int>): ptr<int> {\n"
        << "  s: ptr<int> = call @_rt_empty_string;\n"
        << "  ret s;\n"
        << "}\n\n";

    // Object.copy() : SELF_TYPE
    out << "@Object_copy(self: ptr<int>): ptr<int> {\n"
        << "  one: int = const 1;\n"
        << "  size_ptr: ptr<int> = ptradd self one;\n"
        << "  size: int = load size_ptr;\n"
        << "  copy_ptr: ptr<int> = alloc size;\n"
        << "  i: int = const 0;\n"
        << ".loop:\n"
        << "  cond: bool = lt i size;\n"
        << "  br cond .body .done;\n"
        << ".body:\n"
        << "  src: ptr<int> = ptradd self i;\n"
        << "  dst: ptr<int> = ptradd copy_ptr i;\n"
        << "  val: int = load src;\n"
        << "  store dst val;\n"
        << "  i: int = add i one;\n"
        << "  jmp .loop;\n"
        << ".done:\n"
        << "  ret copy_ptr;\n"
        << "}\n\n";

    // IO.out_string(x: String) : SELF_TYPE
    out << "@IO_out_string(self: ptr<int>, x: ptr<int>): ptr<int> {\n"
        << "  call @_rt_print_string x;\n"
        << "  ret self;\n"
        << "}\n\n";

    // IO.out_int(x: Int) : SELF_TYPE
    out << "@IO_out_int(self: ptr<int>, x: int): ptr<int> {\n"
        << "  print x;\n"
        << "  ret self;\n"
        << "}\n\n";

    // String.length() : Int
    out << "@String_length(self: ptr<int>): int {\n"
        << "  len: int = load self;\n"
        << "  ret len;\n"
        << "}\n\n";

    // String.concat(s: String) : String
    out << "@String_concat(self: ptr<int>, s: ptr<int>): ptr<int> {\n"
        << "  len1: int = load self;\n"
        << "  len2: int = load s;\n"
        << "  total: int = add len1 len2;\n"
        << "  one: int = const 1;\n"
        << "  alloc_sz: int = add total one;\n"
        << "  res: ptr<int> = alloc alloc_sz;\n"
        << "  store res total;\n"
        << "  i: int = const 0;\n"
        << ".loop1:\n"
        << "  c1: bool = lt i len1;\n"
        << "  br c1 .b1 .next;\n"
        << ".b1:\n"
        << "  idx: int = add i one;\n"
        << "  p_src: ptr<int> = ptradd self idx;\n"
        << "  p_dst: ptr<int> = ptradd res idx;\n"
        << "  v: int = load p_src;\n"
        << "  store p_dst v;\n"
        << "  i: int = add i one;\n"
        << "  jmp .loop1;\n"
        << ".next:\n"
        << "  j: int = const 0;\n"
        << ".loop2:\n"
        << "  c2: bool = lt j len2;\n"
        << "  br c2 .b2 .done;\n"
        << ".b2:\n"
        << "  src_idx: int = add j one;\n"
        << "  dst_off: int = add len1 j;\n"
        << "  dst_idx: int = add dst_off one;\n"
        << "  p_src2: ptr<int> = ptradd s src_idx;\n"
        << "  p_dst2: ptr<int> = ptradd res dst_idx;\n"
        << "  v2: int = load p_src2;\n"
        << "  store p_dst2 v2;\n"
        << "  j: int = add j one;\n"
        << "  jmp .loop2;\n"
        << ".done:\n"
        << "  ret res;\n"
        << "}\n\n";
}

// ============================================================================
// 4. CONSTRUTORES DE OBJETOS (@Classe_new)
// ============================================================================
std::string CodeGenerator::emitDefaultValue(const std::string& coolType) {
    if (coolType == "Int") {
        std::string t = newTemp("def_int");
        out << "  " << t << ": int = const 0;\n";
        return t;
    }
    if (coolType == "Bool") {
        std::string t = newTemp("def_bool");
        out << "  " << t << ": bool = const false;\n";
        return t;
    }
    if (coolType == "String") {
        std::string t = newTemp("def_str");
        out << "  " << t << ": ptr<int> = call @_rt_empty_string;\n";
        return t;
    }
    // Ponteiro nulo (0 convertido ou alocado) para objetos não inicializados
    std::string zero = newTemp("zero");
    std::string nullPtr = newTemp("null_ptr");
    out << "  " << zero << ": int = const 0;\n"
        << "  " << nullPtr << ": ptr<int> = inttoptr " << zero << ";\n";
    return nullPtr;
}

void CodeGenerator::emitClassConstructors() {
    const auto& classTable = semantic.getClassTable();

    for (const std::string& clsName : orderedClasses) {
        const auto& layout = layouts.at(clsName);
        currentClassName = clsName;
        tempCounter = 0;

        int totalWords = 2 + static_cast<int>(layout.attributes.size());

        out << "@" << clsName << "_new(): ptr<int> {\n";
        out << "  sz: int = const " << totalWords << ";\n";
        out << "  self: ptr<int> = alloc sz;\n";
        out << "  tag: int = const " << layout.classTag << ";\n";
        out << "  store self tag;\n";
        out << "  one: int = const 1;\n";
        out << "  sz_slot: ptr<int> = ptradd self one;\n";
        out << "  store sz_slot sz;\n";

        // 1. Inicializa todos os atributos com valores padrão
        for (size_t i = 0; i < layout.attributes.size(); ++i) {
            const auto& [attrName, attrType] = layout.attributes[i];
            int offset = 2 + static_cast<int>(i);
            std::string defReg = emitDefaultValue(attrType);

            std::string offReg = newTemp("off");
            std::string slotReg = newTemp("slot");
            out << "  " << offReg << ": int = const " << offset << ";\n";
            out << "  " << slotReg << ": ptr<int> = ptradd self " << offReg << ";\n";

            if (attrType == "Bool") {
                std::string asInt = newTemp("b2i");
                out << "  " << asInt << ": int = bool2int " << defReg << ";\n";
                out << "  store " << slotReg << " " << asInt << ";\n";
            } else if (attrType != "Int") {
                std::string asInt = newTemp("p2i");
                out << "  " << asInt << ": int = ptrtoint " << defReg << ";\n";
                out << "  store " << slotReg << " " << asInt << ";\n";
            } else {
                out << "  store " << slotReg << " " << defReg << ";\n";
            }
        }

        // 2. Avalia expressões de inicialização explícita (x : T <- expr) em ordem de herança
        std::vector<std::string> hierarchy;
        std::string curr = clsName;
        while (!curr.empty()) {
            hierarchy.push_back(curr);
            curr = layouts.at(curr).parent;
        }

        enterLocalScope();
        addLocal("self", "self", "SELF_TYPE");

        for (auto it = hierarchy.rbegin(); it != hierarchy.rend(); ++it) {
            const auto& node = classTable.at(*it);
            for (const auto& feat : node->features) {
                if (!feat->isMethod && feat->initExpr) {
                    std::string valReg = emitExpr(feat->initExpr);
                    int offset = layout.attrOffset.at(feat->name);
                    std::string offReg = newTemp("off");
                    std::string slotReg = newTemp("slot");
                    out << "  " << offReg << ": int = const " << offset << ";\n";
                    out << "  " << slotReg << ": ptr<int> = ptradd self " << offReg << ";\n";

                    if (feat->returnType == "Bool") {
                        std::string asInt = newTemp("b2i");
                        out << "  " << asInt << ": int = bool2int " << valReg << ";\n";
                        out << "  store " << slotReg << " " << asInt << ";\n";
                    } else if (feat->returnType != "Int") {
                        std::string asInt = newTemp("p2i");
                        out << "  " << asInt << ": int = ptrtoint " << valReg << ";\n";
                        out << "  store " << slotReg << " " << asInt << ";\n";
                    } else {
                        out << "  store " << slotReg << " " << valReg << ";\n";
                    }
                }
            }
        }

        exitLocalScope();
        out << "  ret self;\n}\n\n";
    }
}

// ============================================================================
// 5. GERAÇÃO DE EXPRESSÕES (AST -> INSTRUÇÕES BRIL)
// ============================================================================
std::string CodeGenerator::emitStringLiteral(const std::string& value) {
    int len = static_cast<int>(value.size());
    std::string szReg = newTemp("str_sz");
    std::string ptrReg = newTemp("str_ptr");
    std::string lenReg = newTemp("str_len");

    out << "  " << szReg << ": int = const " << (len + 1) << ";\n";
    out << "  " << ptrReg << ": ptr<int> = alloc " << szReg << ";\n";
    out << "  " << lenReg << ": int = const " << len << ";\n";
    out << "  store " << ptrReg << " " << lenReg << ";\n";

    for (int i = 0; i < len; ++i) {
        std::string idxReg = newTemp("idx");
        std::string elemPtr = newTemp("elem");
        std::string chReg = newTemp("ch");
        int ascii = static_cast<unsigned char>(value[i]);

        out << "  " << idxReg << ": int = const " << (i + 1) << ";\n";
        out << "  " << elemPtr << ": ptr<int> = ptradd " << ptrReg << " " << idxReg << ";\n";
        out << "  " << chReg << ": int = const " << ascii << ";\n";
        out << "  store " << elemPtr << " " << chReg << ";\n";
    }
    return ptrReg;
}

// Retorna a distância de herança entre childClass e targetAncestor (0 se iguais, -1 se não herda)
int CodeGenerator::inheritanceDistance(const std::string& childClass,
                                       const std::string& targetAncestor) const {
    int dist = 0;
    std::string curr = childClass;
    while (!curr.empty()) {
        if (curr == targetAncestor) return dist;
        auto it = layouts.find(curr);
        if (it == layouts.end()) break;
        curr = it->second.parent;
        dist++;
    }
    return -1;
}

// Encaixota (box) Int/Bool em um objeto ptr<int> na heap quando atribuído a Object
std::string CodeGenerator::boxValueIfNeeded(const std::string& valReg,
                                            const std::string& fromCoolType,
                                            const std::string& toCoolType) {
    std::string resolvedFrom = resolveCoolType(fromCoolType, currentClassName);
    std::string resolvedTo = resolveCoolType(toCoolType, currentClassName);

    if ((resolvedFrom == "Int" || resolvedFrom == "Bool") && resolvedTo == "Object") {
        int tag = layouts.at(resolvedFrom).classTag;
        std::string sz = newTemp("box_sz");
        std::string ptr = newTemp("box_ptr");
        std::string tagReg = newTemp("box_tag");
        std::string one = newTemp("one");
        std::string two = newTemp("two");
        std::string szSlot = newTemp("sz_slot");
        std::string valSlot = newTemp("val_slot");

        out << "  " << sz << ": int = const 3;\n";
        out << "  " << ptr << ": ptr<int> = alloc " << sz << ";\n";
        out << "  " << tagReg << ": int = const " << tag << ";\n";
        out << "  store " << ptr << " " << tagReg << ";\n";
        out << "  " << one << ": int = const 1;\n";
        out << "  " << szSlot << ": ptr<int> = ptradd " << ptr << " " << one << ";\n";
        out << "  store " << szSlot << " " << sz << ";\n";
        out << "  " << two << ": int = const 2;\n";
        out << "  " << valSlot << ": ptr<int> = ptradd " << ptr << " " << two << ";\n";

        if (resolvedFrom == "Bool") {
            std::string asInt = newTemp("b2i");
            out << "  " << asInt << ": int = bool2int " << valReg << ";\n";
            out << "  store " << valSlot << " " << asInt << ";\n";
        } else {
            out << "  store " << valSlot << " " << valReg << ";\n";
        }
        return ptr;
    }
    return valReg;
}

std::string CodeGenerator::emitExpr(const std::shared_ptr<ExprNode>& expr) {
    if (!expr) {
        std::string dummy = newTemp("zero");
        out << "  " << dummy << ": int = const 0;\n";
        return dummy;
    }

    // 1. Literais
    if (auto intNode = std::dynamic_pointer_cast<IntASTNode>(expr)) {
        std::string reg = newTemp("c_int");
        out << "  " << reg << ": int = const " << intNode->value << ";\n";
        return reg;
    }

    if (auto boolNode = std::dynamic_pointer_cast<BoolASTNode>(expr)) {
        std::string reg = newTemp("c_bool");
        out << "  " << reg << ": bool = const " << (boolNode->value ? "true" : "false") << ";\n";
        return reg;
    }

    if (auto strNode = std::dynamic_pointer_cast<StringASTNode>(expr)) {
        return emitStringLiteral(strNode->value);
    }

    // 2. Identificadores (local/parâmetro -> atributo da classe)
    if (auto objNode = std::dynamic_pointer_cast<ObjectASTNode>(expr)) {
        if (objNode->name == "self") return "self";

        if (const LocalVar* local = lookupLocal(objNode->name)) {
            return local->brilReg;
        }

        // Busca como atributo da classe atual
        const auto& layout = layouts.at(currentClassName);
        int offset = layout.attrOffset.at(objNode->name);
        std::string attrCoolType = layout.attributes[offset - 2].second;

        std::string offReg = newTemp("off");
        std::string slotReg = newTemp("slot");
        std::string rawReg = newTemp("raw");
        out << "  " << offReg << ": int = const " << offset << ";\n";
        out << "  " << slotReg << ": ptr<int> = ptradd self " << offReg << ";\n";
        out << "  " << rawReg << ": int = load " << slotReg << ";\n";

        if (attrCoolType == "Int") return rawReg;
        if (attrCoolType == "Bool") {
            std::string bReg = newTemp("i2b");
            out << "  " << bReg << ": bool = int2bool " << rawReg << ";\n";
            return bReg;
        }
        std::string pReg = newTemp("i2p");
        out << "  " << pReg << ": ptr<int> = inttoptr " << rawReg << ";\n";
        return pReg;
    }

    // 3. Atribuição (x <- expr)
    if (auto assignNode = std::dynamic_pointer_cast<AssignASTNode>(expr)) {
        std::string valReg = emitExpr(assignNode->value);

        if (const LocalVar* local = lookupLocal(assignNode->name)) {
            std::string brilT = coolToBrilType(local->coolType, currentClassName);
            out << "  " << local->brilReg << ": " << brilT << " = id " << valReg << ";\n";
            return valReg;
        }

        // Atribuição em atributo
        const auto& layout = layouts.at(currentClassName);
        int offset = layout.attrOffset.at(assignNode->name);
        std::string attrCoolType = layout.attributes[offset - 2].second;

        std::string offReg = newTemp("off");
        std::string slotReg = newTemp("slot");
        out << "  " << offReg << ": int = const " << offset << ";\n";
        out << "  " << slotReg << ": ptr<int> = ptradd self " << offReg << ";\n";

        if (attrCoolType == "Bool") {
            std::string asInt = newTemp("b2i");
            out << "  " << asInt << ": int = bool2int " << valReg << ";\n";
            out << "  store " << slotReg << " " << asInt << ";\n";
        } else if (attrCoolType != "Int") {
            std::string asInt = newTemp("p2i");
            out << "  " << asInt << ": int = ptrtoint " << valReg << ";\n";
            out << "  store " << slotReg << " " << asInt << ";\n";
        } else {
            out << "  store " << slotReg << " " << valReg << ";\n";
        }
        return valReg;
    }

    // 4. Operações Binárias
    if (auto binOp = std::dynamic_pointer_cast<BinaryOpASTNode>(expr)) {
        std::string l = emitExpr(binOp->left);
        std::string r = emitExpr(binOp->right);
        std::string res = newTemp("bin");

        if (binOp->op == "+") { out << "  " << res << ": int = add " << l << " " << r << ";\n"; return res; }
        if (binOp->op == "-") { out << "  " << res << ": int = sub " << l << " " << r << ";\n"; return res; }
        if (binOp->op == "*") { out << "  " << res << ": int = mul " << l << " " << r << ";\n"; return res; }
        if (binOp->op == "/") { out << "  " << res << ": int = div " << l << " " << r << ";\n"; return res; }
        if (binOp->op == "<") { out << "  " << res << ": bool = lt " << l << " " << r << ";\n"; return res; }
        if (binOp->op == "<=") { out << "  " << res << ": bool = le " << l << " " << r << ";\n"; return res; }
        if (binOp->op == "=") { out << "  " << res << ": bool = eq " << l << " " << r << ";\n"; return res; }
    }

    // 5. Operações Unárias
    if (auto unOp = std::dynamic_pointer_cast<UnaryOpASTNode>(expr)) {
        std::string opnd = emitExpr(unOp->operand);
        if (unOp->op == "~") {
            std::string zero = newTemp("zero");
            std::string res = newTemp("neg");
            out << "  " << zero << ": int = const 0;\n";
            out << "  " << res << ": int = sub " << zero << " " << opnd << ";\n";
            return res;
        }
        if (unOp->op == "not") {
            std::string res = newTemp("not");
            out << "  " << res << ": bool = not " << opnd << ";\n";
            return res;
        }
        if (unOp->op == "isvoid") {
            std::string opType = resolveCoolType(unOp->operand->inferredType, currentClassName);
            std::string res = newTemp("isvoid");
            if (opType == "Int" || opType == "Bool") {
                out << "  " << res << ": bool = const false;\n";
            } else {
                std::string asInt = newTemp("p2i");
                std::string zero = newTemp("zero");
                out << "  " << asInt << ": int = ptrtoint " << opnd << ";\n";
                out << "  " << zero << ": int = const 0;\n";
                out << "  " << res << ": bool = eq " << asInt << " " << zero << ";\n";
            }
            return res;
        }
    }

    // 6. Instanciação: new T
    if (auto newNode = std::dynamic_pointer_cast<NewASTNode>(expr)) {
        std::string targetClass = resolveCoolType(newNode->typeName, currentClassName);
        if (targetClass == "Int" || targetClass == "Bool" || targetClass == "String") {
            return emitDefaultValue(targetClass);
        }
        std::string objReg = newTemp("obj");
        out << "  " << objReg << ": ptr<int> = call @" << targetClass << "_new;\n";
        return objReg;
    }

    // 7. Bloco { e1; e2; ... }
    if (auto blockNode = std::dynamic_pointer_cast<BlockASTNode>(expr)) {
        std::string lastReg;
        for (const auto& e : blockNode->expressions) {
            lastReg = emitExpr(e);
        }
        return lastReg;
    }

    // 8. Condicional: if cond then e1 else e2 fi
    if (auto ifNode = std::dynamic_pointer_cast<IfASTNode>(expr)) {
        std::string condReg = emitExpr(ifNode->cond);
        std::string thenLbl = newLabel("then");
        std::string elseLbl = newLabel("else");
        std::string endLbl = newLabel("endif");
        std::string resReg = newTemp("if_res");
        std::string resBrilType = coolToBrilType(ifNode->inferredType, currentClassName);

        out << "  br " << condReg << " " << thenLbl << " " << elseLbl << ";\n";
        out << thenLbl << ":\n";
        std::string thenVal = emitExpr(ifNode->thenExpr);
        out << "  " << resReg << ": " << resBrilType << " = id " << thenVal << ";\n";
        out << "  jmp " << endLbl << ";\n";

        out << elseLbl << ":\n";
        std::string elseVal = emitExpr(ifNode->elseExpr);
        out << "  " << resReg << ": " << resBrilType << " = id " << elseVal << ";\n";
        out << "  jmp " << endLbl << ";\n";

        out << endLbl << ":\n";
        return resReg;
    }

    // 9. Laço: while cond loop body pool
    if (auto whileNode = std::dynamic_pointer_cast<WhileASTNode>(expr)) {
        std::string headLbl = newLabel("while_cond");
        std::string bodyLbl = newLabel("while_body");
        std::string exitLbl = newLabel("while_end");

        out << "  jmp " << headLbl << ";\n";
        out << headLbl << ":\n";
        std::string condReg = emitExpr(whileNode->cond);
        out << "  br " << condReg << " " << bodyLbl << " " << exitLbl << ";\n";

        out << bodyLbl << ":\n";
        emitExpr(whileNode->body);
        out << "  jmp " << headLbl << ";\n";

        out << exitLbl << ":\n";
        return emitDefaultValue("Object");
    }

    // 10. Variáveis locais: let x : T [<- init], ... in body
    if (auto letNode = std::dynamic_pointer_cast<LetASTNode>(expr)) {
        int scopes = 0;
        for (const auto& bind : letNode->bindings) {
            std::string initReg = bind.init ? emitExpr(bind.init) : emitDefaultValue(bind.type);
            std::string localReg = newTemp("let_" + bind.name);
            std::string brilT = coolToBrilType(bind.type, currentClassName);

            out << "  " << localReg << ": " << brilT << " = id " << initReg << ";\n";
            enterLocalScope();
            addLocal(bind.name, localReg, bind.type);
            scopes++;
        }

        std::string bodyReg = emitExpr(letNode->body);
        while (scopes-- > 0) exitLocalScope();
        return bodyReg;
    }

    // 11. Chamada de método local: id(args...) -> dispatch dinâmico em self
    if (auto localCall = std::dynamic_pointer_cast<LocalCallASTNode>(expr)) {
        std::vector<std::string> argRegs;
        for (const auto& arg : localCall->args) {
            argRegs.push_back(emitExpr(arg));
        }

        std::string retBrilType = coolToBrilType(localCall->inferredType, currentClassName);
        std::string resReg = newTemp("call_res");
        out << "  " << resReg << ": " << retBrilType << " = call @dispatch_" << localCall->name
            << " self";
        for (const auto& r : argRegs) out << " " << r;
        out << ";\n";
        return resReg;
    }

    // 12. Dispatch: expr[@Type].metodo(args...)
    if (auto dispNode = std::dynamic_pointer_cast<DispatchASTNode>(expr)) {
        std::string recvReg = emitExpr(dispNode->expr);
        std::vector<std::string> argRegs;
        for (const auto& arg : dispNode->args) {
            argRegs.push_back(emitExpr(arg));
        }

        std::string retBrilType = coolToBrilType(dispNode->inferredType, currentClassName);
        std::string resReg = newTemp("disp_res");

        // Se for dispatch estático (@Type), chama a implementação daquela classe diretamente
        if (!dispNode->typeExpr.empty()) {
            const std::string& implClass = layouts.at(dispNode->typeExpr).methodImpl.at(dispNode->name);
            out << "  " << resReg << ": " << retBrilType << " = call @" << implClass << "_"
                << dispNode->name << " " << recvReg;
        } else {
            out << "  " << resReg << ": " << retBrilType << " = call @dispatch_" << dispNode->name
                << " " << recvReg;
        }
        for (const auto& r : argRegs) out << " " << r;
        out << ";\n";
        return resReg;
    }

    // 13. Case: case expr of x1 : T1 => e1; ... esac
    if (auto caseNode = std::dynamic_pointer_cast<CaseASTNode>(expr)) {
        std::string subjReg = emitExpr(caseNode->expr);
        std::string subjCoolType = resolveCoolType(caseNode->expr->inferredType, currentClassName);

        std::string resReg = newTemp("case_res");
        std::string resBrilType = coolToBrilType(caseNode->inferredType, currentClassName);
        std::string endLbl = newLabel("endcase");
        std::string abortLbl = newLabel("case_abort");

        std::string tagReg = newTemp("case_tag");

        // 1. Obtém a classTag dinâmica do sujeito do case (e aborta se for void)
        if (subjCoolType == "Int" || subjCoolType == "Bool") {
            int staticTag = layouts.at(subjCoolType).classTag;
            out << "  " << tagReg << ": int = const " << staticTag << ";\n";
        } else {
            std::string asInt = newTemp("p2i");
            std::string zero = newTemp("zero");
            std::string isNull = newTemp("isnull");
            std::string validLbl = newLabel("case_valid");

            out << "  " << asInt << ": int = ptrtoint " << subjReg << ";\n";
            out << "  " << zero << ": int = const 0;\n";
            out << "  " << isNull << ": bool = eq " << asInt << " " << zero << ";\n";
            out << "  br " << isNull << " " << abortLbl << " " << validLbl << ";\n";
            out << validLbl << ":\n";
            out << "  " << tagReg << ": int = load " << subjReg << ";\n";
        }

        // Cria um rótulo para cada ramo do case
        std::vector<std::string> branchLabels;
        for (size_t i = 0; i < caseNode->branches.size(); ++i) {
            branchLabels.push_back(newLabel("case_br_" + std::to_string(i)));
        }

        // 2. Para cada classe existente no programa, determina o ramo mais específico
        // (menor distância na hierarquia de herança) e emite o desvio pela tag
        int checkIdx = 0;
        for (const std::string& clsName : orderedClasses) {
            int bestBranch = -1;
            int bestDist = 1e9;

            for (size_t i = 0; i < caseNode->branches.size(); ++i) {
                int dist = inheritanceDistance(clsName, caseNode->branches[i].type);
                if (dist >= 0 && dist < bestDist) {
                    bestDist = dist;
                    bestBranch = static_cast<int>(i);
                }
            }

            // Se esta classe casa com algum ramo do case, emite a comparação de tag
            if (bestBranch >= 0) {
                std::string nextChk = newLabel("case_chk_" + std::to_string(checkIdx++));
                std::string clsTagReg = newTemp("ctag");
                std::string eqReg = newTemp("ceq");

                out << "  " << clsTagReg << ": int = const " << layouts.at(clsName).classTag << ";\n";
                out << "  " << eqReg << ": bool = eq " << tagReg << " " << clsTagReg << ";\n";
                out << "  br " << eqReg << " " << branchLabels[bestBranch] << " " << nextChk << ";\n";
                out << nextChk << ":\n";
            }
        }

        // Se nenhuma tag casou (ou se o objeto era void), aborta em tempo de execução
        out << abortLbl << ":\n";
        std::string dummySelf = emitDefaultValue("Object");
        out << "  call @Object_abort " << dummySelf << ";\n";
        std::string abortVal = emitDefaultValue(caseNode->inferredType);
        out << "  " << resReg << ": " << resBrilType << " = id " << abortVal << ";\n";
        out << "  jmp " << endLbl << ";\n";

        // 3. Emite o corpo de cada ramo ligando a variável local ao valor do sujeito
        for (size_t i = 0; i < caseNode->branches.size(); ++i) {
            const auto& br = caseNode->branches[i];
            out << branchLabels[i] << ":\n";

            enterLocalScope();
            std::string boundReg = newTemp("case_" + br.name);
            std::string brilBranchType = coolToBrilType(br.type, currentClassName);

            // Se o sujeito era Int/Bool primitivo e o ramo espera Object, encaixota
            std::string preparedVal = boxValueIfNeeded(subjReg, subjCoolType, br.type);
            out << "  " << boundReg << ": " << brilBranchType << " = id " << preparedVal << ";\n";
            addLocal(br.name, boundReg, br.type);

            std::string brResult = emitExpr(br.expr);
            // Garante compatibilidade de tipo caso o resultado do case seja Object
            std::string finalBrResult = boxValueIfNeeded(brResult, br.expr->inferredType, caseNode->inferredType);
            out << "  " << resReg << ": " << resBrilType << " = id " << finalBrResult << ";\n";

            exitLocalScope();
            out << "  jmp " << endLbl << ";\n";
        }

        out << endLbl << ":\n";
        return resReg;
    }

    return emitDefaultValue("Object");
}

// ============================================================================
// 6. MÉTODOS DO USUÁRIO, DESPACHANTES DINÂMICOS E @main
// ============================================================================
void CodeGenerator::emitUserMethods() {
    const auto& classTable = semantic.getClassTable();

    for (const std::string& clsName : orderedClasses) {
        if (clsName == "Object" || clsName == "IO" || clsName == "Int" ||
            clsName == "String" || clsName == "Bool") {
            continue;
        }

        currentClassName = clsName;
        const auto& clsNode = classTable.at(clsName);

        for (const auto& feat : clsNode->features) {
            if (!feat->isMethod) continue;

            tempCounter = 0;
            labelCounter = 0;
            enterLocalScope();
            addLocal("self", "self", "SELF_TYPE");

            std::string retBrilType = coolToBrilType(feat->returnType, clsName);
            out << "@" << clsName << "_" << feat->name << "(self: ptr<int>";

            for (const auto& formal : feat->formals) {
                std::string pBrilType = coolToBrilType(formal->type, clsName);
                std::string pReg = "arg_" + formal->name;
                out << ", " << pReg << ": " << pBrilType;
                addLocal(formal->name, pReg, formal->type);
            }
            out << "): " << retBrilType << " {\n";

            std::string bodyReg = emitExpr(feat->body);
            out << "  ret " << bodyReg << ";\n}\n\n";

            exitLocalScope();
        }
    }
}

void CodeGenerator::emitDispatchers() {
    const auto& classMethods = semantic.getClassMethods();

    // Coleta todos os métodos distintos e suas assinaturas
    struct DispatchSignature {
        std::string returnType;
        std::vector<std::string> paramTypes;
    };
    std::unordered_map<std::string, DispatchSignature> uniqueMethods;

    for (const std::string& clsName : orderedClasses) {
        if (!classMethods.count(clsName)) continue;
        for (const auto& [mName, mSym] : classMethods.at(clsName)) {
            if (!uniqueMethods.count(mName)) {
                DispatchSignature sig;
                sig.returnType = coolToBrilType(mSym.returnType, clsName);
                for (const auto& [pName, pType] : mSym.formals) {
                    sig.paramTypes.push_back(coolToBrilType(pType, clsName));
                }
                uniqueMethods[mName] = std::move(sig);
            }
        }
    }

    // Gera @dispatch_<metodo>(self: ptr<int>, ...) comparando a classTag de self
    for (const auto& [mName, sig] : uniqueMethods) {
        out << "@dispatch_" << mName << "(self: ptr<int>";
        for (size_t i = 0; i < sig.paramTypes.size(); ++i) {
            out << ", p" << i << ": " << sig.paramTypes[i];
        }
        out << "): " << sig.returnType << " {\n";
        out << "  tag: int = load self;\n";

        int checkIdx = 0;
        for (const std::string& clsName : orderedClasses) {
            const auto& layout = layouts.at(clsName);
            if (!layout.methodImpl.count(mName)) continue;

            const std::string& implClass = layout.methodImpl.at(mName);
            std::string matchLbl = ".match_" + std::to_string(checkIdx);
            std::string nextLbl = ".next_" + std::to_string(checkIdx);

            out << "  t_" << checkIdx << ": int = const " << layout.classTag << ";\n";
            out << "  c_" << checkIdx << ": bool = eq tag t_" << checkIdx << ";\n";
            out << "  br c_" << checkIdx << " " << matchLbl << " " << nextLbl << ";\n";
            out << matchLbl << ":\n";
            out << "  res_" << checkIdx << ": " << sig.returnType << " = call @" << implClass
                << "_" << mName << " self";
            for (size_t i = 0; i < sig.paramTypes.size(); ++i) {
                out << " p" << i;
            }
            out << ";\n";
            out << "  ret res_" << checkIdx << ";\n";
            out << nextLbl << ":\n";
            checkIdx++;
        }

        // Fallback caso a tag não seja encontrada
        out << "  call @Object_abort self;\n";
        std::string fallback = emitDefaultValue(sig.returnType == "int" ? "Int"
                                                : sig.returnType == "bool" ? "Bool"
                                                                           : "Object");
        out << "  ret " << fallback << ";\n}\n\n";
    }
}

void CodeGenerator::emitMainEntry() {
    const auto& mainRetCool = semantic.getClassMethods().at("Main").at("main").returnType;
    std::string mainRetBril = coolToBrilType(mainRetCool, "Main");

    out << "@main {\n"
        << "  m: ptr<int> = call @Main_new;\n"
        << "  res: " << mainRetBril << " = call @Main_main m;\n"
        << "  ret;\n"
        << "}\n";
}

std::string CodeGenerator::generate() {
    buildClassLayouts();
    emitRuntimeHelpers();
    emitBuiltInMethods();
    emitClassConstructors();
    emitUserMethods();
    emitDispatchers();
    emitMainEntry();
    return out.str();
}
