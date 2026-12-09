#include "string_literals.hpp"

#include "core/integer_type.hpp"

#include <llvm/IR/Constants.h>
#include <llvm/IR/DerivedTypes.h>
#include <llvm/IR/GlobalVariable.h>
#include <llvm/IR/LLVMContext.h>
#include <llvm/IR/Module.h>
#include <llvm/IR/Type.h>
#include <llvm/Support/Alignment.h>

#include <string>
#include <string_view>

namespace backend {
    namespace {

        std::string decode_string(std::string_view spelling) {
            const usize quote = spelling.find('"');
            if (quote == std::string_view::npos || spelling.size() <= quote + 1) {
                return {};
            }

            if (quote > 0 && spelling[quote - 1] == 'R') {
                const usize open = spelling.find('(', quote + 1);
                if (open == std::string_view::npos) {
                    return {};
                }
                const std::string_view delimiter = spelling.substr(quote + 1, open - quote - 1);
                const std::string closing = std::string(")") + std::string(delimiter) + "\"";
                const usize close = spelling.rfind(closing);
                if (close == std::string_view::npos || close < open) {
                    return {};
                }
                return std::string(spelling.substr(open + 1, close - open - 1));
            }

            if (spelling.substr(quote, 3) == "\"\"\"") {
                usize begin = quote + 3;
                const usize end = spelling.size() >= 3 ? spelling.size() - 3 : begin;
                if (begin < end && spelling[begin] == '\\' && begin + 1 < end &&
                    (spelling[begin + 1] == '\n' || spelling[begin + 1] == '\r')) {
                    ++begin;
                    if (spelling[begin++] == '\r' && begin < end && spelling[begin] == '\n') {
                        ++begin;
                    }
                }
                return std::string(spelling.substr(begin, end - begin));
            }

            const usize end = spelling.back() == '"' ? spelling.size() - 1 : spelling.size();
            std::string value;
            for (usize index = quote + 1; index < end; ++index) {
                char character = spelling[index];
                if (character == '\\' && index + 1 < end) {
                    character = spelling[++index];
                    switch (character) {
                    case 'a':
                        character = '\a';
                        break;
                    case 'b':
                        character = '\b';
                        break;
                    case 'f':
                        character = '\f';
                        break;
                    case 'n':
                        character = '\n';
                        break;
                    case 'r':
                        character = '\r';
                        break;
                    case 't':
                        character = '\t';
                        break;
                    case 'v':
                        character = '\v';
                        break;
                    default:
                        break;
                    }
                    if (character >= '0' && character <= '7') {
                        unsigned value_of_escape = static_cast<unsigned>(character - '0');
                        for (usize digit_count = 1;
                             digit_count < 3 && index + 1 < end && spelling[index + 1] >= '0' && spelling[index + 1] <= '7';
                             ++digit_count) {
                            value_of_escape = value_of_escape * 8 + static_cast<unsigned>(spelling[++index] - '0');
                        }
                        character = static_cast<char>(value_of_escape & 0xffU);
                    } else if (character == 'u' || character == 'U') {
                        const usize digit_count = character == 'u' ? 4 : 8;
                        u32 code_point = 0;
                        for (usize digit_index = 0; digit_index < digit_count && index + 1 < end; ++digit_index) {
                            const char digit = spelling[++index];
                            const unsigned value_of_digit = digit >= '0' && digit <= '9' ? static_cast<unsigned>(digit - '0')
                                                            : digit >= 'a' && digit <= 'f'
                                                                ? static_cast<unsigned>(digit - 'a') + 10
                                                                : static_cast<unsigned>(digit - 'A') + 10;
                            code_point = code_point * 16 + value_of_digit;
                        }
                        if (code_point <= 0x7f) {
                            value.push_back(static_cast<char>(code_point));
                        } else if (code_point <= 0x7ff) {
                            value.push_back(static_cast<char>(0xc0 | (code_point >> 6)));
                            value.push_back(static_cast<char>(0x80 | (code_point & 0x3f)));
                        } else if (code_point <= 0xffff) {
                            value.push_back(static_cast<char>(0xe0 | (code_point >> 12)));
                            value.push_back(static_cast<char>(0x80 | ((code_point >> 6) & 0x3f)));
                            value.push_back(static_cast<char>(0x80 | (code_point & 0x3f)));
                        } else {
                            value.push_back(static_cast<char>(0xf0 | (code_point >> 18)));
                            value.push_back(static_cast<char>(0x80 | ((code_point >> 12) & 0x3f)));
                            value.push_back(static_cast<char>(0x80 | ((code_point >> 6) & 0x3f)));
                            value.push_back(static_cast<char>(0x80 | (code_point & 0x3f)));
                        }
                        continue;
                    } else if (character == 'x' && index + 1 < end) {
                        unsigned value_of_escape = 0;
                        while (index + 1 < end) {
                            const char digit = spelling[index + 1];
                            unsigned value_of_digit = 0;
                            if (digit >= '0' && digit <= '9') {
                                value_of_digit = static_cast<unsigned>(digit - '0');
                            } else if (digit >= 'a' && digit <= 'f') {
                                value_of_digit = static_cast<unsigned>(digit - 'a') + 10;
                            } else if (digit >= 'A' && digit <= 'F') {
                                value_of_digit = static_cast<unsigned>(digit - 'A') + 10;
                            } else {
                                break;
                            }
                            value_of_escape = (value_of_escape * 16 + value_of_digit) & 0xffU;
                            ++index;
                        }
                        character = static_cast<char>(value_of_escape);
                    }
                }
                value.push_back(character);
            }
            return value;
        }

    } // namespace

    llvm::Value* lower_string(std::string_view spelling, llvm::Module& module) {
        auto& context = module.getContext();
        llvm::Constant* data = llvm::ConstantDataArray::getString(context, decode_string(spelling), true);
        auto* global =
            new llvm::GlobalVariable(module, data->getType(), true, llvm::GlobalValue::PrivateLinkage, data, ".str");
        global->setUnnamedAddr(llvm::GlobalValue::UnnamedAddr::Global);
        global->setAlignment(llvm::Align(1));
        llvm::Constant* zero = llvm::ConstantInt::get(llvm::Type::getInt32Ty(context), 0);
        llvm::Constant* indices[] = {zero, zero};
        return llvm::ConstantExpr::getInBoundsGetElementPtr(data->getType(), global, indices);
    }

} // namespace backend
