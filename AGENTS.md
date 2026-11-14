# Rx 编译器项目协作指南

本文件适用于整个仓库，依据 `docs/prompt1.md` 至 `docs/prompt4.md` 整理，保存长期适用的项目背景、协作方式与技术约定。

`prompt*.md` 是各阶段的历史交接记录，其中的进度、测试数量、提交号、环境状态和“下一步”可能已经过时。接手任务时结合当前源码、配置和实际测试判断，不直接沿用历史结论。用户在当前任务中的明确要求优先于本文件。

## 协作方式

- 这是编译器课程项目，核心代码由用户自己实现。AI 主要提供规范讲解、设计讨论、接口和骨架、实现步骤、伪代码、代码审查与调试支持，不整段代写语义分析、IR、CodeGen 或优化算法。
- 用户要求“检查”“review”时，阅读实现、构建并运行相关检查，指出问题和修复位置；不修改源码。用户明确要求修改时，可以围绕指定问题做定点修改，保持现有架构和实现风格。
- 用户询问某个函数如何实现时，结合现有声明、数据字段和已完成的辅助函数说明，解释输入、输出、局部状态和处理过程，用具体例子展示函数之间的配合。
- 中文交流。审查结论尽量给出具体文件、函数、行号、触发条件与影响；区分实际错误、尚未实现的功能和可选改进，不把风格建议当成功能缺陷。
- 将阶段任务拆成可独立实现和验证的小步。介绍新阶段时，围绕当前目标给出规范阅读位置、相关测试、预期能力和必要的自测，不一次铺开后续所有阶段。
- 用户请求 Git 指令时提供指令；只有明确要求执行相应操作时才执行提交或推送。

## 项目目标与范围

- 目标语言是 Rx，即课程规定的 Rust 裁剪子集；实现使用 C++17 与 ANTLR4，目标架构是小端 RV32IM / ILP32，执行环境是 REIMU。
- 中间表示必须保留有效的 LLVM IR，并能输出 `.ll`。IR 阶段允许使用 Clang 验证和编译 IR；最终 CodeGen 必须由自研后端生成汇编，不能调用 LLVM/Clang 代替指令选择、寄存器分配或程序汇编生成。
- 课程要求的优化包括寄存器分配、内联、死代码消除、常量传播、尾递归优化、除法/模数优化。具体实施顺序参考当前阶段文档，不据此推断已经实现。
- 以 `rx-spec-zh/` 和课程要求为准，不按完整 Rust 的能力扩展项目。顶层 `use` 和 lifetime 语法按规范丢弃；不实现完整的所有权、借用或 lifetime 检查器。
- 规范排除的 UB 不作为额外实现目标；名字、类型、place 可变性、保护名、常量、递归布局、derive 能力及函数签名等必查规则仍需保留。具体边界先查 UB 章节，不把“不可达”当作跳过全部语义检查的理由。

## 阅读入口与目录

按任务阅读相关资料，不要求每次完整重读所有历史文档：

| 位置 | 用途 |
| --- | --- |
| `docs/requirement.md` | 课程目标、验收与 AI 使用要求 |
| `rx-spec-zh/` | 语言规范；尤其是 `01-undefined-behavior/` 和当前任务涉及的章节 |
| `docs/DESIGN.md` | 现有架构、语义规则映射、IR 设计及衔接约定 |
| `docs/PHASE1.md`、`PHASE2.md`、`PHASE3.md` | 前端、IR、CodeGen 的阶段实施参考 |
| `docs/PLAN.md` | 总体计划与测试流程；早期设想需要对照实际实现 |
| `docs/prompt*.md` | 历史背景和设计原因，不作为当前进度的唯一依据 |
| `tests/official/`、`tests/custom/` | 官方用例和自定义回归，结合对应 manifest 阅读 |
| `src/main.cpp`、`src/driver.*` | CLI、阶段分发、文件输入输出和诊断 |
| `src/ast/` | AST、ParseTree 到 AST 的构建、AST dump |
| `src/sema/` | 符号、类型、布局、常量、表达式检查与语义旁表 |
| `src/ir/` | 内存 LLVM IR、builder、类型映射与 lowering |
| `src/codegen/` | 后端类型解码、布局、操作数、ABI 和 MIR 等模块 |
| `grammar/`、`src/generated/`、`scripts/gen_parser.sh` | ANTLR 文法、已提交的生成文件和生成脚本 |
| `runtime/`、`vendor/REIMU/` | 运行时接口与目标程序执行环境 |
| `config.mk`、`scripts/test.py` | 测试阶段接线、过滤器、输出与执行合同 |

## 架构与实现约定

基本数据流为 ParseTree → AST → 语义分析 → 内存 LLVM Module。IR 路径输出 `.ll`，自研后端从同一份 Module 继续生成 MIR 和 RV32IM 汇编。

- AST 子节点由 `std::unique_ptr` 持有，保留现有所有权模型。语义类型、绑定、常量和布局等信息优先复用语义层旁表，避免在后续阶段重新做名字解析和类型推断。
- 全局符号、函数/方法签名先收集再处理函数体，支持前向引用和互递归；新增处理不能重新引入声明顺序依赖。
- 沿用所在模块的码风：2 空格缩进、K&R 大括号、`T *p` / `T &r`，成员名不加尾下划线。编号、无效值、错误处理方式与现有接口一致，不为统一形式擅自重构其他模块。
- 修改文法后使用现有脚本重新生成 ANTLR 源码，并检查文法与生成文件保持一致。`src/generated/` 已纳入版本管理，评测构建不应依赖临时下载 Java 工具或生成器。

### IR 与后端衔接

- `IrGenerator::buildModule` 构建内存 Module，`generate` 保留 LLVM 文本输出路径。后端消费内存 Module，不先打印 `.ll` 再实现完整的 LLVM 文本解析器。
- `Module::validate()` 与后端解码/使用处的检查各有范围。先确认已有检查负责什么，不因新阶段开始就默认新增一套独立校验框架；遇到不支持的指令或形式应明确失败，不能静默跳过。
- 语义层 Rx 类型编号与后端 LLVM 子集类型编号用途不同，不混用。后端复用已有类型、布局和操作数接口，不重复实现同一职责。
- bool 的 SSA 值使用 `i1`，字段/元素等存储使用 `i8`，保留必要的 `zext/trunc`；RV32 下整数和指针的大小、对齐以已有布局规则为准。
- Box 在 IR 中表示为指向目标对象的 `ptr`。Vec 布局固定为 `{ptr data, i32 len, i32 cap}`，大小 12、对齐 4，字段偏移为 0、4、8。
- Struct、Array、Vec 在现有 LLVM IR 中保持 first-class aggregate。后端用存储承载聚合值时必须保留值快照语义，不能把快照的承载地址变成源对象别名。
- Box/Vec 操作及 clone/eq 已降为普通 IR。后端编译这些指令，不另做一套 AST 容器 lowering，也不因进入 CodeGen 就重写运行时布局。内部聚合 ABI 与外部 runtime ABI 的边界参考 `docs/PHASE3.md` 及当前实现。
- 源 main 使用 `_rx_main`，机器入口 `main` 的 wrapper 已在 Module 中生成；后端不得重复生成入口。普通函数、方法及派生辅助函数沿用现有命名规则。
- 构建 clone/eq 等辅助函数时，保留预留函数容量与分阶段创建的处理。`Module` 中的函数保存在 vector 中，扩容可能使持有的指针/引用失效；不能边追加边无条件复用旧地址。
- `__rx_alloc`、`memmove` 等接口沿用 `runtime/` 的签名。当前评测构建复制预生成的 `runtime/runtime.s`，不要无故增加评测环境对 Clang 的依赖。

## 构建与验证

本地常用构建：

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build -j8
git diff --check
```

`config.mk` 的评测 BUILD 使用较小并行度以适应内存限制，不能照搬本地高并行设置。

按改动范围选择验证：

```bash
# 语义检查
make test FILTER=official:semantic STAGE=semantic
make test FILTER=custom:semantic STAGE=semantic

# IR 回归
make test STAGE=ir

# 后端接通相应阶段后使用
make test STAGE=codegen
```

- 小改动先验证相关函数或主题用例，阶段收尾及影响较大时跑完整回归；修改语义接口需要同时关注语义与下游 IR。纯文档改动不要求重跑编译器全量测试。
- 新接口尚未被 CLI 调用时，旧测试通过不能证明新接口正确，需要独立检查实际调用新接口，并覆盖成功、失败和关键边界。
- 查看 `config.mk` 确认目标阶段已接通。IR runner 会调用 Clang 处理 `.ll`，CodeGen runner 直接运行后端产出的汇编；不能把 IR 通过当作自研 CodeGen 通过。
- 可用 `FILTER` 缩小范围，`VERBOSE=true` 显示逐用例信息。失败时先复现单文件，再检查 `target/tests/run-*/` 中对应命令、stdout 和 stderr，必要时使用调试器。
- CLI 成功退出 0，编译失败退出 1；崩溃和超时不能作为合法拒绝。诊断和调试信息不得混入正式 `.ll` 或 `.s` 产物。
- 报告实际执行的命令、结果和未覆盖范围，不把计划复选框或历史通过数量当作本次验证结果。
