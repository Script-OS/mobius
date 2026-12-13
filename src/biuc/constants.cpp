#include "utils/regexp.hpp"

namespace biuc::constants
{
    biuc::regexp::RegExp EmptyLineRE(u8R"(^\s*$)");
    biuc::regexp::RegExp IndentRE(u8R"(^(\s*))");
    biuc::regexp::RegExp CommentRE(u8R"(^#.*$)");
    biuc::regexp::RegExp StrRE(u8R"(^((^\'((\\[\\\"\'abtnvfer0])|(\\x[\da-fA-F]{2})|(\\u[\da-fA-F]{4})|(\\U[\da-fA-F]{8})|[^\'\\])*\')|(^\"((\\[\\\"\'abtnvfer0])|(\\x[\da-fA-F]{2})|(\\u[\da-fA-F]{4})|(\\U[\da-fA-F]{8})|[^\"\\])*\")))");
    biuc::regexp::RegExp SymbolRE(u8R"(^([\-~]>|<[<=]?|>[>=]?|[=!]=|[\(\)\[\]{},\.\+\-\*/%~&\|\^:@=]))");
    biuc::regexp::RegExp WordRE(u8R"(^(_?[\p{L}\d][\p{L}\d_]*)|(((((0|([1-9](_?\d+)*))\.(\d(_?\d+)*)?)|(\.\d(_?\d+)*))([eE]-?(0|([1-9](_?\d+)*)))?)|((0|([1-9](_?\d+)*))[eE]-?(0|([1-9](_?\d+)*))))((?![\p{L}\d_])|$))");
    biuc::regexp::RegExp FloatRE(u8R"(^(((((0|([1-9](_?\d+)*))\.(\d(_?\d+)*)?)|(\.\d(_?\d+)*))([eE]-?(0|([1-9](_?\d+)*)))?)|((0|([1-9](_?\d+)*))[eE]-?(0|([1-9](_?\d+)*))))((?![\p{L}\d_])|$))");
    biuc::regexp::RegExp ConstantDecIntRE(u8R"(^(0|([1-9](_?\d+)*))((?![\p{L}\d_])|$))");

    biuc::regexp::RegExp IdentifierRE(u8R"(^(_*\p{L}[\p{L}\d_]*))");
}
