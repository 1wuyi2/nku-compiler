#include <frontend/ast/visitor/sementic_check/ast_checker.h>
#include <debug.h>

namespace FE::AST
{
    namespace
    {
        bool isScalar(Type* type)
        {
            if (!type || type->getTypeGroup() != TypeGroup::BASIC) return false;
            const Type_t kind = type->getBaseType();
            return kind == Type_t::BOOL || kind == Type_t::INT || kind == Type_t::LL || kind == Type_t::FLOAT;
        }

        bool isTensor(Type* type)
        {
            return type && type->getTypeGroup() == TypeGroup::TENSOR;
        }

        bool isTensorArithmetic(Operator op)
        {
            return op == Operator::ADD || op == Operator::SUB || op == Operator::MUL ||
                   op == Operator::DIV || op == Operator::MOD;
        }

        bool isIntegral(Type* type)
        {
            if (!isScalar(type)) return false;
            const Type_t kind = type->getBaseType();
            return kind == Type_t::BOOL || kind == Type_t::INT || kind == Type_t::LL;
        }

        bool isUnaryOperator(Operator op) { return op == Operator::ADD || op == Operator::SUB || op == Operator::NOT; }

        bool isBinaryOperator(Operator op)
        {
            switch (op)
            {
                case Operator::ADD:
                case Operator::SUB:
                case Operator::MUL:
                case Operator::DIV:
                case Operator::MOD:
                case Operator::GT:
                case Operator::GE:
                case Operator::LT:
                case Operator::LE:
                case Operator::EQ:
                case Operator::NEQ:
                case Operator::AND:
                case Operator::OR: return true;
                default: return false;
            }
        }
    }  // namespace

    bool ASTChecker::visit(LeftValExpr& node)
    {
        // TODO(Lab3-1): 实现左值表达式的语义检查
        // 检查变量是否存在，处理数组下标访问，进行类型检查和常量折叠
        node.attr.arrayDims.clear();
        VarAttr* attr = symTable.getSymbol(node.entry);
        if (!attr)
        {
            const std::string name = node.entry ? node.entry->getName() : "<null>";
            reportError(node, "use of undeclared variable '" + name + "'");
            node.isLval               = false;
            node.attr.val.value.type  = voidType;
            node.attr.val.isConstexpr = false;
            return false;
        }

        bool result = true;
        const size_t indexCount = node.indices ? node.indices->size() : 0;
        const size_t rank = attr->arrayDims.size();
        const bool tensor = isTensor(attr->type);
        if (tensor && indexCount != 0 && indexCount != rank)
        {
            reportError(node, "tensor access requires all subscripts");
            result = false;
        }
        if (indexCount > rank)
        {
            reportError(node, "too many subscripts for variable '" + node.entry->getName() + "'");
            result = false;
        }
        if (node.indices)
        {
            for (auto* index : *node.indices)
            {
                if (!index)
                {
                    reportError(node, "missing array subscript");
                    result = false;
                    continue;
                }
                if (!apply(*this, *index))
                {
                    result = false;
                    continue;
                }
                if (!isIntegral(index->attr.val.value.type))
                {
                    reportError(*index, "array subscript must have integer type");
                    result = false;
                }
            }
        }

        node.isLval               = result;
        node.attr.val.isConstexpr = false;
        if (!result)
        {
            node.attr.val.value.type = voidType;
            return false;
        }
        // 完整下标得到标量；无下标或部分下标得到数组/子数组地址类型。
        if (tensor)
            node.attr.val.value.type = indexCount == 0 ? attr->type
                : TypeFactory::getBasicType(attr->type->getBaseType());
        else
            node.attr.val.value.type = indexCount < rank ? TypeFactory::getPtrType(attr->type) : attr->type;
        node.attr.arrayDims.assign(attr->arrayDims.begin() + indexCount, attr->arrayDims.end());
        if (rank == 0 && attr->isConstDecl && !attr->initList.empty())
        {
            node.attr.val.value       = attr->initList.front();
            node.attr.val.isConstexpr = evaluateConstants;
        }
        else if (rank > 0 && indexCount == rank && attr->isConstDecl &&
                 evaluateConstants && !attr->initList.empty())
        {
            // 常量数组的完整常量下标：按行主序计算线性偏移。
            // 动态下标或越界下标不折叠，避免编译器自身访问越界。
            size_t offset = 0;
            bool canFold = true;
            for (size_t d = 0; d < rank; ++d)
            {
                const auto& index = (*node.indices)[d]->attr.val;
                if (!index.isConstexpr || attr->arrayDims[d] <= 0)
                {
                    canFold = false;
                    break;
                }
                const long long value = index.getLL();
                if (value < 0 || value >= attr->arrayDims[d])
                {
                    canFold = false;
                    break;
                }
                offset = offset * static_cast<size_t>(attr->arrayDims[d]) + static_cast<size_t>(value);
            }
            if (canFold && offset < attr->initList.size())
            {
                node.attr.val.value = attr->initList[offset];
                node.attr.val.isConstexpr = true;
            }
        }
        return true;
    }

    bool ASTChecker::visit(LiteralExpr& node)
    {
        // 示例实现：字面量表达式的语义检查
        // 字面量总是编译期常量，直接设置属性
        node.attr.val.isConstexpr = evaluateConstants;
        node.attr.val.value       = node.literal;
        return true;
    }

    bool ASTChecker::visit(UnaryExpr& node)
    {
        // TODO(Lab3-1): 实现一元表达式的语义检查
        // 访问子表达式，检查操作数类型，调用类型推断函数
        node.attr.op              = node.op;
        node.attr.val.value.type  = voidType;
        node.attr.val.isConstexpr = false;
        if (!node.expr)
        {
            reportError(node, "missing operand for unary operator '" + toString(node.op) + "'");
            return false;
        }

        const bool childOk = apply(*this, *node.expr);
        Type*      type    = node.expr->attr.val.value.type;
        node.attr.arrayDims.clear();
        if (childOk && isTensor(type))
        {
            if (node.op != Operator::ADD && node.op != Operator::SUB)
            {
                reportError(node, "unsupported unary operator for tensor");
                return false;
            }
            node.attr.val.value.type = type;
            node.attr.arrayDims = node.expr->attr.arrayDims;
            return true;
        }
        if (!childOk || !isScalar(type))
        {
            if (childOk)
                reportError(node,
                    "invalid operand type '" + (type ? type->toString() : std::string("<null>")) +
                        "' for unary operator '" + toString(node.op) + "'");
            return false;
        }
        if (!isUnaryOperator(node.op))
        {
            reportError(node, "invalid unary operator '" + toString(node.op) + "'");
            return false;
        }

        bool hasError = false;
        node.attr.val = typeInfer(node.expr->attr.val, node.op, node, hasError);
        if (!evaluateConstants) node.attr.val.isConstexpr = false;
        return !hasError;
    }

    bool ASTChecker::visit(BinaryExpr& node)
    {
        // TODO(Lab3-1): 实现二元表达式的语义检查
        // 访问左右子表达式，检查操作数类型，调用类型推断
        node.attr.op              = node.op;
        node.attr.val.value.type  = voidType;
        node.attr.val.isConstexpr = false;
        if (!node.lhs || !node.rhs)
        {
            reportError(node, "missing operand for binary operator '" + toString(node.op) + "'");
            return false;
        }

        const bool lhsOk = apply(*this, *node.lhs);
        //短路求值
        bool skipRhsEvaluation = false;
        if ((node.op == Operator::AND || node.op == Operator::OR) && lhsOk && node.lhs->attr.val.isConstexpr &&
            isScalar(node.lhs->attr.val.value.type))
        {
            const bool lhsValue = node.lhs->attr.val.getBool();
            skipRhsEvaluation   = (node.op == Operator::AND && !lhsValue) || (node.op == Operator::OR && lhsValue);
        }

        const bool oldEvaluateConstants = evaluateConstants;
        if (skipRhsEvaluation) evaluateConstants = false;
        bool rhsOk = false;
        try
        {
            rhsOk = apply(*this, *node.rhs);
        } catch (...)
        {
            evaluateConstants = oldEvaluateConstants;
            throw;
        }
        evaluateConstants = oldEvaluateConstants;

        Type* lhsType = node.lhs->attr.val.value.type;
        Type* rhsType = node.rhs->attr.val.value.type;
        node.attr.arrayDims.clear();
        if (!lhsOk || !rhsOk) return false;
        const bool leftTensor = isTensor(lhsType);
        const bool rightTensor = isTensor(rhsType);
        const auto& leftShape = node.lhs->attr.arrayDims;
        const auto& rightShape = node.rhs->attr.arrayDims;

        if (node.op == Operator::ASSIGN)
        {
            auto* lval = dynamic_cast<LeftValExpr*>(node.lhs);
            if (!lval || !lval->isLval || !lval->entry)//赋值左侧是有效的 LeftValExpr
            {
                reportError(node, "left operand of assignment is not a modifiable lvalue");
                return false;
            }
            VarAttr* var = symTable.getSymbol(lval->entry);
            if (!var)
            {
                // LeftValExpr already reports this case; keep the expression invalid.
                return false;
            }
            if (var->isConstDecl)
            {
                reportError(node, "assignment to const variable '" + lval->entry->getName() + "'");
                return false;
            }
            if (leftTensor || rightTensor)
            {
                if (!leftTensor || !rightTensor || lhsType != rhsType || !tensorShapesCompatible(leftShape, rightShape))
                {
                    reportError(node, "tensor assignment type or shape mismatch");
                    return false;
                }
                node.attr.val.value.type = lhsType;
                node.attr.arrayDims = leftShape;
                return true;
            }
            if (!isScalar(lhsType) || !isScalar(rhsType))
            {
                reportError(node, "incompatible operand types for assignment");
                return false;
            }
            node.attr.val.value.type  = lhsType;
            node.attr.val.isConstexpr = false;
            return true;
        }

        // 张量运算在进入原有标量 typeInfer 前单独推导类型及形状。
        if (node.op == Operator::MATMUL)
        {
            if (!leftTensor || !rightTensor || lhsType != rhsType ||
                leftShape.size() != 2 || rightShape.size() != 2 ||
                (rightShape[0] != -1 && leftShape[1] != rightShape[0]))
            {
                reportError(node, "matrix multiplication requires matching rank-2 tensors and inner dimension");
                return false;
            }
            node.attr.val.value.type = lhsType;
            node.attr.arrayDims = {leftShape[0], rightShape[1]};
            return true;
        }
        if (leftTensor || rightTensor)
        {
            if (!isTensorArithmetic(node.op))
            {
                reportError(node, "unsupported binary operator for tensor");
                return false;
            }
            Type* tensorType = leftTensor ? lhsType : rhsType;
            Type* otherType = leftTensor ? rhsType : lhsType;
            if (!otherType || (leftTensor && rightTensor ? lhsType != rhsType
                : !isScalar(otherType) || otherType->getBaseType() != tensorType->getBaseType()))
            {
                reportError(node, "tensor arithmetic element type mismatch");
                return false;
            }
            if (leftTensor && rightTensor && !tensorShapesCompatible(leftShape, rightShape))
            {
                reportError(node, "tensor arithmetic shape mismatch");
                return false;
            }
            if (node.op == Operator::MOD && tensorType->getBaseType() != Type_t::INT)
            {
                reportError(node, "tensor modulus requires int element type");
                return false;
            }
            if ((node.op == Operator::DIV || node.op == Operator::MOD) && !rightTensor &&
                node.rhs->attr.val.isConstexpr && !node.rhs->attr.val.getBool())
            {
                reportError(node, "tensor arithmetic with zero divisor");
                return false;
            }
            node.attr.val.value.type = tensorType;
            node.attr.arrayDims = leftTensor ? leftShape : rightShape;
            if (leftTensor && rightTensor && node.attr.arrayDims[0] == -1)
                node.attr.arrayDims[0] = rightShape[0];
            return true;
        }
        if (!isBinaryOperator(node.op))
        {
            reportError(node, "invalid binary operator '" + toString(node.op) + "'");
            return false;
        }
        if (!isScalar(lhsType) || !isScalar(rhsType))
        {
            reportError(node, "invalid operand type for binary operator '" + toString(node.op) + "'");
            return false;
        }
        if (node.op == Operator::MOD && (!isIntegral(lhsType) || !isIntegral(rhsType)))
        {
            reportError(node, "operator '%' requires integer operands");
            return false;
        }

        if (skipRhsEvaluation)
        {
            node.attr.val = ExprValue(VarValue(node.op == Operator::OR), true);
            return true;
        }

        bool hasError = false;
        node.attr.val = typeInfer(node.lhs->attr.val, node.rhs->attr.val, node.op, node, hasError);
        if (!evaluateConstants) node.attr.val.isConstexpr = false;
        return !hasError;
    }

    bool ASTChecker::visit(CallExpr& node)
    {
        // TODO(Lab3-1): 实现函数调用表达式的语义检查
        // 检查函数是否存在，访问实参列表，检查参数数量和类型匹配
        node.attr.val.value.type  = voidType;
        node.attr.val.isConstexpr = false;

        bool result = true;
        if (node.args)
        {
            for (auto* arg : *node.args)
            {
                if (!arg)
                {
                    reportError(node, "null argument in function call");
                    result = false;
                    continue;
                }
                result &= apply(*this, *arg);
            }
        }

        const std::string name = node.func ? node.func->getName() : "<null>";
        if (!node.func)
        {
            reportError(node, "call has no function name");
            return false;
        }
        if (symTable.getSymbol(node.func))
        {
            reportError(node, "called object '" + name + "' is not a function");
            return false;
        }

        auto found = funcDecls.find(node.func);
        if (found == funcDecls.end() || !found->second)
        {
            reportError(node, "call to undeclared function '" + name + "'");
            return false;
        }

        FuncDeclStmt* function       = found->second;
        const size_t  argumentCount  = node.args ? node.args->size() : 0;
        const size_t  parameterCount = function->params ? function->params->size() : 0;
        if (argumentCount != parameterCount)
        {
            reportError(node,
                "function '" + name + "' expects " + std::to_string(parameterCount) + " argument(s), but " +
                    std::to_string(argumentCount) + " were provided");
            result = false;
        }

        const size_t commonCount = std::min(argumentCount, parameterCount);
        for (size_t i = 0; i < commonCount; ++i)
        {
            ExprNode*        argument  = (*node.args)[i];
            ParamDeclarator* parameter = (*function->params)[i];
            if (!argument || !parameter) continue;

            Type*      argumentType  = argument->attr.val.value.type;
            Type*      parameterType = parameter->type;
            // 前向调用也能根据语法中的 dims 确定形参是指针类型。
            if (parameterType && !isTensor(parameterType) && parameter->dims && !parameter->dims->empty())
                parameterType = TypeFactory::getPtrType(parameterType);
            const bool bothScalar    = isScalar(argumentType) && isScalar(parameterType);
            const bool exactType     = argumentType && parameterType &&
                                   argumentType->getTypeGroup() == parameterType->getTypeGroup() &&
                                   argumentType->getBaseType() == parameterType->getBaseType();
            // 数组 I/O 库函数的参数是连续元素缓冲区，允许同基类型的张量。
            const bool tensorIO = isTensor(argumentType) && parameterType &&
                parameterType->getTypeGroup() == TypeGroup::POINTER &&
                argumentType->getBaseType() == parameterType->getBaseType() &&
                (name == "getarray" || name == "getfarray" || name == "putarray" || name == "putfarray");
            if (!bothScalar && !exactType && !tensorIO)
            {
                reportError(node,
                    "argument " + std::to_string(i + 1) + " of function '" + name + "' has type '" +
                        (argumentType ? argumentType->toString() : std::string("<null>")) +
                        "', but parameter type is '" +
                        (parameterType ? parameterType->toString() : std::string("<null>")) + "'");
                result = false;
            }
        }

        node.attr.val.value.type = function->retType ? function->retType : voidType;
        node.attr.arrayDims.clear();
        if (isTensor(node.attr.val.value.type))
        {
            if (function->attr.arrayDims.empty())
            {
                reportError(node, "tensor return shape not yet known for function '" + name + "'");
                result = false;
            }
            else node.attr.arrayDims = function->attr.arrayDims;
        }
        if (result && node.args)
            for (auto* arg : *node.args)
                if (arg->attr.val.value.type && (arg->attr.val.value.type->getTypeGroup() == TypeGroup::POINTER ||
                    isTensor(arg->attr.val.value.type)))
                {
                    arrayCalls.push_back(&node);
                    break;
                }
        return result;
    }

    bool ASTChecker::visit(CommaExpr& node)
    {
        // TODO(Lab3-1): 实现逗号表达式的语义检查
        // 依序访问各子表达式，结果为最后一个表达式的属性
        node.attr.val.value.type  = voidType;
        node.attr.val.isConstexpr = false;
        if (!node.exprs || node.exprs->empty())
        {
            reportError(node, "empty comma expression");
            return false;
        }

        bool result       = true;
        bool allConstexpr = true;
        bool found        = false;
        for (auto* expr : *node.exprs)
        {
            if (!expr)
            {
                reportError(node, "null expression in comma expression");
                result       = false;
                allConstexpr = false;
                continue;
            }
            const bool ok = apply(*this, *expr);
            result &= ok;
            allConstexpr &= ok && expr->attr.val.isConstexpr;
            node.attr = expr->attr;
            found     = true;
        }
        if (!found) return false;
        node.attr.val.isConstexpr = result && allConstexpr;
        return result;
    }
}  // namespace FE::AST
