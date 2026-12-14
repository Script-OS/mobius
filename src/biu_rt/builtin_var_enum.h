#ifndef BIU_RT_BUILTIN_VAR_ENUM_H
#define BIU_RT_BUILTIN_VAR_ENUM_H

// builtin 模块导出变量（closure 变量环境）的**顺序契约**（docs/builtin.md §3、
// docs/runtime/layout.md §4）。
//
// `builtin` 的 27 个导出变量顺序固定，编译期据此把标识符解析成「builtin 导出下标」，
// 运行期用 `biu_builtin_var_at(ctx, index)` 直取（O(1)，无名字比较）。因此本文件是
// 名字与顺序的**唯一定义**——builtin.c 建 closure 时按这里的名字填表，前端
// （`src/biuc/scope.hpp`）按这里的名字建编译期名字表。两边任何一方漏改都会先在
// `static_assert(BIU_BUILTIN_COUNT == 27)` 或 `[builtin]` 用例上暴露。
//
// 这些变量**默认可见**：源码里无需 `import builtin` 即可直接引用（docs/grammar/exp.md
// §9.8）；模块作用域的同名绑定会遮蔽它们。
//
// 本文件刻意**零依赖**（不 include 任何头、不含 extern 数据），C 与 C++ 均可直接包含。

#ifdef __cplusplus
extern "C"
{
#endif

typedef enum biu_builtin_var_index
{
    BIU_BUILTIN_NONE = 0,       // 无实体对象（变量值为 NULL = 语言层 builtin.None）
    BIU_BUILTIN_ANY,            // class：任意类型约束
    BIU_BUILTIN_CLASS,          // class：所有 class 对象的元类型
    BIU_BUILTIN_FUNC,           // class：函数描述对象的类型
    BIU_BUILTIN_TYPE_SPEC,      // class：类型特化对象
    BIU_BUILTIN_TYPE_VAR,       // class：类型变量（含 Self 占位符）
    BIU_BUILTIN_ENUM,           // class：枚举类型
    BIU_BUILTIN_SYMBOL,         // class：枚举成员符号
    BIU_BUILTIN_INTERFACE,      // class：接口
    BIU_BUILTIN_TYPE_EXP,       // class：类型表达式
    BIU_BUILTIN_MODULE,         // class：module 对象的类型
    BIU_BUILTIN_BOOL,           // enum：布尔（成员符号 False / True）
    BIU_BUILTIN_FALSE,          // symbol：builtin.Bool.False
    BIU_BUILTIN_TRUE,           // symbol：builtin.Bool.True
    BIU_BUILTIN_OPERATOR,       // enum：可重载运算符（成员符号表 22 项，见 op_enum.h）
    BIU_BUILTIN_INT,            // class：任意精度整数（docs/runtime/bigint.md）
    // 迭代协议（docs/grammar/iter.md）：两个接口对象。**尾部追加**——既有 0..15 的
    // 下标因此保持不变（生成代码里的下标记号、测试对表、ctx->builtins 锚点解析都不受影响）。
    BIU_BUILTIN_ITERABLE,  // interface：可迭代对象（成员 iter → builtin.Iterator）
    BIU_BUILTIN_ITERATOR,  // interface：迭代器（成员 next → Any、done → Bool）
    // 类方法标记（docs/grammar/class.md §6）：builtin 导出的**真实函数对象**——
    // 给实参函数对象打 classmethod 标签并原样返回。**尾部追加**（既有 0..17 下标不变）。
    BIU_BUILTIN_CLASSMETHOD, // func：把函数对象标记为类方法
    // 运算符实现装饰器（docs/grammar/class.md §6.3）：builtin 导出的**真实函数对象**
    // （type → 函数描述对象、extendType = BIU_FUNC_EXTEND_TYPE），参数 = 运算符枚举成员。
    // 编译器在装饰器位置识别 `@op(Operator.<名>)` 后把它从运行期装饰链里摘掉，据实参
    // 在编译期定位 `__op_table` 槽位；直接调用 `op(x)` 则是恒等 + 校验（ops.h §6.2）。
    // **尾部追加**（既有 0..18 下标不变）。
    BIU_BUILTIN_OP,         // func：运算符实现装饰器
    // 类型转换函数（docs/grammar/exp.md §5.3、docs/builtin.md §3）：
    // `convert(obj, type)` 的真实函数对象，委托 biu_call_convert；**尾部追加**
    //（既有 0..19 下标不变）。
    BIU_BUILTIN_CONVERT,    // func：类型转换入口
    // UTF-8 字符串类型（docs/runtime/string.md）：**尾部追加**——既有 0..20 下标不变。
    BIU_BUILTIN_STR,        // class：UTF-8 字符串
    // 64 位浮点类型（docs/runtime/float.md）：**尾部追加**——既有 0..22 下标不变。
    BIU_BUILTIN_FLOAT,      // class：64 位 IEEE 754 binary64
    // 泛型可变顺序容器（docs/runtime/list.md）：**尾部追加**——既有 0..23 下标不变。
    BIU_BUILTIN_LIST,       // class：List{Elem}
    // 泛型键值容器（docs/runtime/dict.md）：**尾部追加**——既有 0..24 下标不变。
    BIU_BUILTIN_DICT,       // class：Dict{Key, Value}
    BIU_BUILTIN_EXCEPTION,  // class：Exception（message / trace）
    // 泛型唯一元素容器（docs/runtime/set.md）：尾部追加；Exception 保持 25。
    BIU_BUILTIN_SET,        // class：Set{Elem}
    BIU_BUILTIN_COUNT      // 27：上界 / 越界哨兵
} biu_builtin_var_index;

// 导出下标 → 变量名（越界 → NULL）。builtin.c 建 closure 与前端建编译期名字表共用。
// `static inline`：C / C++ 各自内部链接，不产生导出符号、不引入外部依赖。
static inline const char *biu_builtin_var_name(biu_builtin_var_index index)
{
    switch (index)
    {
    case BIU_BUILTIN_NONE:
        return "None";
    case BIU_BUILTIN_ANY:
        return "Any";
    case BIU_BUILTIN_CLASS:
        return "Class";
    case BIU_BUILTIN_FUNC:
        return "Func";
    case BIU_BUILTIN_TYPE_SPEC:
        return "TypeSpec";
    case BIU_BUILTIN_TYPE_VAR:
        return "TypeVar";
    case BIU_BUILTIN_ENUM:
        return "Enum";
    case BIU_BUILTIN_SYMBOL:
        return "Symbol";
    case BIU_BUILTIN_INTERFACE:
        return "Interface";
    case BIU_BUILTIN_TYPE_EXP:
        return "TypeExp";
    case BIU_BUILTIN_MODULE:
        return "Module";
    case BIU_BUILTIN_BOOL:
        return "Bool";
    case BIU_BUILTIN_FALSE:
        return "False";
    case BIU_BUILTIN_TRUE:
        return "True";
    case BIU_BUILTIN_OPERATOR:
        return "Operator";
    case BIU_BUILTIN_INT:
        return "Int";
    case BIU_BUILTIN_ITERABLE:
        return "Iterable";
    case BIU_BUILTIN_ITERATOR:
        return "Iterator";
    case BIU_BUILTIN_CLASSMETHOD:
        return "classmethod";
    case BIU_BUILTIN_OP:
        return "op";
    case BIU_BUILTIN_CONVERT:
        return "convert";
    case BIU_BUILTIN_STR:
        return "Str";
    case BIU_BUILTIN_FLOAT:
        return "Float";
    case BIU_BUILTIN_LIST:
        return "List";
    case BIU_BUILTIN_DICT:
        return "Dict";
    case BIU_BUILTIN_EXCEPTION:
        return "Exception";
    case BIU_BUILTIN_SET:
        return "Set";
    default:
        return NULL;
    }
}

// 契约自检：导出变量个数被冻结。增删 builtin 导出变量必须同步本文件（以及
// builtin.c 的 closure 填充与 docs/builtin.md §3 的表格）。
#ifdef __cplusplus
static_assert(BIU_BUILTIN_COUNT == 27, "builtin 必须有 27 个导出变量（docs/builtin.md §3）");
#else
_Static_assert(BIU_BUILTIN_COUNT == 27, "builtin 必须有 27 个导出变量（docs/builtin.md §3）");
#endif

#ifdef __cplusplus
}
#endif

#endif // BIU_RT_BUILTIN_VAR_ENUM_H
