# Rx 编译器作战计划（C++ + ANTLR）

> 依据 `requirement.md`：第 4 周 AST 验收、第 8 周 IR 验收、第 12 周 CodeGen 验收、第 16 周 Optimize 验收。
> 把开学第一周记为 W1；如果现在已经到第 N 周，压缩前面部分。语义分析是地基，可以压缩打磨，不能压缩正确性。
> 实现语言：Modern C++（已实测可用的工具链见第 4 节）。
> 语言规范已发布：https://acmclasscourse-2025.github.io/rx-compiler-specification/
> 当前进度以第 0 节和实际验收记录为准；后续周次保留课程原排期含义。

---

## 0. 进度追踪（2026-11-20）

当前已完成前端、IR、自研 CodeGen 和基础线性扫描。下表是本次实际验证，后面的周次仍作为原课程排期参考。

| 阶段 | 当前实现与验证 |
| --- | --- |
| 环境与骨架 | C++17 / ANTLR / CMake，CLI、runtime 和 REIMU 已接通 |
| AST + 语义 | AST 构建与输出已实现；本次官方 236、自定义 124 个语义用例通过 |
| IR | 内存 Module 与 LLVM 文本输出分离；230 个源码 / 294 次运行通过 |
| CodeGen | 类型、布局、ABI、指令选择、聚合快照、GEP、调用和汇编输出完成 |
| 基础寄存器分配 | CFG 活跃性 + 保守区间 + s0–s11 线性扫描；保留全栈模式 |
| CodeGen 验收 | 两种模式各 230 个源码 / 294 次运行通过；460 份汇编通过 Clang 及本地控制流距离检查 |
| 边界验收 | 大帧、超过 1 MiB 的远控制流、递归栈峰值、外部 ABI 通过，维持 1 MiB 栈限制 |
| Optimize | 基础寄存器分配已完成；其余优化尚未实现，本次未运行 optimization 性能集 |

实际命令、日志、边界与限制见 [PHASE3 验收记录](PHASE3.md#4-c10-实际验收记录2026-11-20)。
性能数据保存于 [codegen-baseline.json](codegen-baseline.json)：相同的 294 次运行中，
linear 相比 stack 的动态访存指令减少 67.71%，cycles 减少 65.18%。

阶段四待办：

- [ ] 建立 official:optimization 正确性与 cycles 基线。
- [ ] 常量传播与分支折叠。
- [ ] 死代码消除。
- [ ] 函数内联。
- [ ] 源码尾递归优化。
- [ ] 常量除法/模优化。
- [ ] 按热点决定是否调优寄存器分配，再做全量回归。

---

## 1. 先记住三件事

1. **测试集就是需求文档**。`tests/official/semantic/<主题>/*.rx` 每个目录对应一个功能点，`rej-` 文件名直接写明了拒绝理由。
2. **每个阶段的验收 = 对应测试集全绿**，不是“我觉得写完了”。
3. **Code Review 失败 = 该阶段未完成**。每阶段都要能讲清自己的设计，而不只是跑通。

评分：AST 15%、IR 15%、CodeGen 20%、Optimize 通过测试 35% + 排名 15%。

流水线与交付物：

```
.rx → ANTLR Lexer/Parser → 语法树 → 你自己建 AST → 语义分析 → ①LLVM IR(.ll) → clang → .s
                                                              └→ ②自研 MIR → RV32IM 汇编(.s) → REIMU
① 第 8 周 IR 验收   ② 第 12 周 CodeGen 验收；后续优化按变换需要选择 IR/MIR 层，第 16 周验收
```

---

## 2. 资料清单（按阶段读，别一次全读）

| 阶段 | 必读 | 重点 |
|---|---|---|
| 全程 | `README-ZH.md`、`scripts/test.py`、`tests/official/manifest.schema.json` | 测试怎么调你的编译器、退出码规则、日志在哪 |
| W1 | [Rx 规范](https://acmclasscourse-2025.github.io/rx-compiler-specification/)：按 `undefined-behavior` → `tokens` → `items` → `types` → `expressions` → `grammar-summary` 顺序 | 可丢弃语法（`grammar.html`）、UB 清单（`undefined-behavior`）、名字与保护名（`names`） |
| W1 | `grammar/Lexer.g4`、`grammar/Parser.g4` | 为什么有 `condition*`/`statement*`/`closed*` 这些影子规则；lexer mode 处理 `>` `>>` `>>=` |
| W2-4 | `tests/official/semantic` 全部 `.rx` + 规范 `statements`/`expressions`/`builtin-traits`/`heap`/`const_eval` | 类型/可变性/方法解析/派生/容器的精确行为 |
| W5-8 | [LLVM LangRef](https://llvm.org/docs/LangRef.html) + [Kaleidoscope 教程](https://llvm.org/docs/tutorial/) + 规范 `backend`/`heap` | 数据类型、alloca/load/store/GEP、入口约定、runtime 接口、data layout |
| W9-12 | RISC-V psABI（ILP32）、RV32IM 指令表、`vendor/REIMU` README/docs、规范 `backend` | 外部边界寄存器/栈对齐、`.data/.rodata` 汇编、REIMU 兼容约束 |
| W13-16 | 《Engineering a Compiler》SSA/数据流/寄存器分配章节；Hacker's Delight 第 10 章 | SCCP、线性扫描、常量除法魔术数 |
| 扩展 | [Compiler for Mx* 编译器随笔](https://darksharpness.top/CompilerMx/)、[Writing a Compiler for Rust](https://norb.space/blog/writing-a-compiler-for-rust)、[compiler-101](https://github.com/ACMClassCourses/compiler-101/tree/main) | 学长学姐的架构与优化经验（注意部分技术针对旧语言/旧规范） |

### 规范关键结论（2025 版，先读，避免做多余的检查）

- **可丢弃语法**：顶层 `use` 声明和整套 lifetime 语法（参数、标注、实参、bound、where）解析后直接丢弃；不做 import 解析/别名/冲突检查，不做 lifetime 名称检查或借用检查。AST 下降时删掉即可。
- **规范列为 UB、测试不会出现的**（因此不用实现）：所有权/借用/lifetime 有效性错误、移动后使用、函数作为值、跨类型 `==`、对二进制/一元/借用运算做 expected type 传播、省略 `Box::new`/`Vec::new` 的具体类型实参、零大小数据（空结构体、零长数组、零大小字段/绑定/参数）、文档注释等。
- **仍然必须检查**：名字、类型、place 可变性（**包括不可达代码中**）；保护名（`u32/isize/usize/bool/Box/Vec/Copy/Clone/PartialEq/Eq` 不能作 struct 名；`get_i32/print_i32/println_i32` 不能作局部绑定）；局部名与可见非限定常量冲突也是 UB。
- **语言范围**：无用户 trait、枚举、模式匹配、非 unit 元组、类型参数/泛型、模块、宏、unsafe；`Box`/`Vec` 为内建；derive 只有 `Copy/Clone/PartialEq/Eq`；无整数溢出检查；常量求值仅限受限上下文。
- **IR 硬要求**：必须用 LLVM IR 作为中间表示并能输出文本 `.ll`；最终汇编必须由自研后端生成，Clang 用于独立 IR/汇编验证和开发环境的 C runtime 编译。
- **入口**：导出 C ABI 的机器符号 `main`，内部调用源 `main` 后返回 0；推荐 wrapper + 内部 mangled 符号（源 `main` 的递归调用走内部符号）。
- **运行时**：I/O 内建 `get_i32/print_i32/println_i32`；堆分配 `void* __rx_alloc(u32 size, u32 align)`；**不要求释放，允许泄漏**；`bool` 1 字节、引用 4 字节、结构体字段按声明顺序等参考布局见 `backend.html`。
- **调用约定**：内部约定自由；仅机器 `main`、课程 C runtime、REIMU libc 边界必须遵守 ILP32 psABI，栈 16 字节对齐。
- **汇编**：GNU 风格文本汇编，必须同时被 Clang 集成汇编器和 REIMU 接受。
- **优化**：规范明确“No specific optimization is mandatory”；课程 `requirement.md` 另列六项必做，按课程要求执行。
- **文法同步**：修改 `grammar/` 后重跑生成脚本与解析回归，保持已提交的生成文件同步。

---

## 3. 测试运行器关键规则（来自 `scripts/test.py`）

- Semantic：编译器退出码必须 **恰好** 0（accept）或 **恰好** 1（reject）；其他退出码/信号/超时都算失败。
- IR：你的 `IR` 命令把 `.ll` 写到 `{output}`，runner 再调用 `clang-22 -S -x ir ... -O0`；每个 io 输出必须逐字节匹配期望。
- Codegen：你的 `CODEGEN` 直接产出 `.s`，runner 和 `{runtime}` 一起交给 REIMU 运行。
- Optimization：判定同 codegen；`RUN` 里给了 `{profile}` 时才会报告 REIMU cycles（不能用 `--silent`）。
- `BUILD` 每次测试只跑一次（上限 300s），必须留下 `{runtime}` 普通文件（可以空，≤8MiB）。
- 失败日志在 `target/tests/run-xxxx/NNNN/`：`.command` / `.stdout` / `.stderr`。
- `FILTER` 是 `tests` 下的目录名，用 `:` 连接；多个用 `,`；`STAGE` 可选。
- 对每个 `stage=codegen` 用例，runner 会自动补一个 `ir` 用例（所以 `STAGE=ir` 会跑所有 codegen 用例的 IR 路径）。
- `parse`/`lex` 用例被 runner 跳过，不用管。

---

## 4. 构建与项目骨架

源码和生成的 ANTLR 文件已纳入版本管理。普通构建直接使用现有生成文件，不要求评测环境临时下载生成器。

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build -j8
```

- CLI：`rxc --stage ast|semantic|ir|codegen <source> [-o <output>] [--regalloc stack|linear]`。
- `--stage ast` 输出 AST；语法或语义错误退出 1，成功退出 0。
- `config.mk` 的 BUILD 使用较低并行度，并复制已提交的 `runtime/runtime.s`，避免评测构建依赖 Clang。
- `CODEGEN` 调用自研后端，默认 linear；IR runner 单独调用 Clang 验证 `.ll`。
- 修改 `grammar/` 后才运行 `scripts/gen_parser.sh`，同步提交 `src/generated/` 并验证解析/语义行为。
- 不把临时计划、构建产物和测试日志加入提交；不为清理临时计划改动 `.gitignore`。

---

## 5. W1-W4：AST + 语义分析（最关键的一阶段）

### 每周任务

| 周 | 读 | 写 | 验收命令 |
|---|---|---|---|
| W1 | Rx 规范（先读 `undefined-behavior`/`grammar`）、g4、test.py | 解析跑通；AST 节点定义；`RxParserBaseVisitor` → AST；丢弃 `use`/lifetime；`--stage ast` | 能解析 semantic 全部源码无语法错误 |
| W2 | 规范 `names`/`const_eval`；`entry`、`names-and-shadowing`、`namespace-errors` 用例 | 全局符号表、作用域链、名字解析、重复定义、受限常量求值、保护名 | `make test FILTER=official:semantic:entry,official:semantic:names-and-shadowing,official:semantic:namespace-errors,official:semantic:constant-errors STAGE=semantic` |
| W3 | `integer-arithmetic`、`casts-and-literals`、`boolean-and-short-circuit`、`loops-and-jumps`、`structs-and-fields`、`methods-and-self` 用例 | 类型系统、运算符检查、if/loop/break/continue、never 类型、结构体字段、方法解析 | A 组 + B 组（见下） |
| W4 | 剩余所有 semantic 用例；规范 `heap`/`builtin-traits`/`references` | 引用与 place 可变性、Copy 分类、Box/Vec/derive/impl/递归布局；补齐边界 | `make test FILTER=official:semantic STAGE=semantic` 全绿，准备 Review |

### 语义测试的攻克顺序（由易到难）

```sh
# A 组：基础
official:semantic:entry,names-and-shadowing,integer-arithmetic,shifts,casts-and-literals,
constants-and-paths,constant-errors,boolean-and-short-circuit,blocks-if-and-never,
loops-and-jumps,compound-assignment,source-main-calls
# B 组：结构体/容器
official:semantic:structs-and-fields,methods-and-self,builtin-io,box-and-moves,arrays,
vec-operations,vec-index-mutability,nested-containers,expected-types,evaluation-order-and-temporaries
# C 组：引用与可变性
official:semantic:references-and-mutability,scalar-reference-operators,reference-coercions,
reference-lub,lifetimes-and-use,copy-clone-and-equality,runtime-value-merges,
loop-state-merges,live-state-calls,aggregate-arguments-and-reference-fields
# D 组：递归/派生/impl
official:semantic:recursive-layout,recursive-traits,trait-dispatch-and-reference-equality,invalid-impls-and-generics
# E 组：错误检查
official:semantic:namespace-errors,protected-names,unreachable-checks
# F 组：综合，最后做
official:semantic:comprehensive-*
```

### 设计要点（教程部分）

- **AST 与语法树分离**：`condition*` / `statement*` / `closed*` 只是 ANTLR 消歧用的影子规则，你的 AST 里不存在这些区分，统一成 `BinaryExpr`、`IfExpr`、`BlockExpr` 等；从语法树下降时顺便剥掉语法糖。
- **解析后丢弃 `use` 与 lifetime**：不建 import 表、不做别名/冲突/生命周期检查；规范保证这些用例不会出现。
- **节点带 span**（起止偏移 + 行列），语义报错全靠它。
- **TypeRef（语法）与 Type（语义）分离**：`[i32; 3]`、`&mut T` 先建成语法结构，再在语义阶段解析成规范化类型。
- **类型用 interning**：类型指针唯一化，判等就是指针比较；结构体布局在此阶段算好（偏移/大小/对齐），递归布局（值包含自身）报错。
- **两遍扫描**：第一遍收集顶层 item（函数/结构体/常量/impl），第二遍检查函数体。
- **不需要所有权/借用/lifetime 检查器**：移动后使用、借用冲突都不必报错（规范列为 UB，测试不出现）。但仍要实现 **place 可变性检查**（赋值/可变借用/`&mut self` receiver，含不可达代码），以及 `Copy` 分类——它用于数组重复字面量规则和后续代码生成选择 copy/move。
- **方法解析顺序**：固有 `impl` 方法优先于 derive 生成的 `clone/eq`；点调用可能要自动引用/解引用一层；“多个不同方法同时匹配”属于 UB，不用处理歧义。
- **运算符即能力**：`==`/`!=` 要求 `PartialEq` 且两侧同源类型（跨类型相等是 UB）；`+=` 等复合赋值要求可变左值。
- **推导与 expected type**：整数字面量按“后缀 → expected type → `i32` 兜底”选型；规范保证不会要求 expected type 穿透二元/一元/借用运算；`if/else` 两分支求公共类型；`return`/`break`/`continue` 是 never 类型。
- **零大小数据**：空结构体、零长数组、零大小字段/绑定/参数都是 UB，可直接拒绝或不做支持。
- 文法里 `genericParams` 只接受生命周期参数，说明用户自定义类型泛型被裁掉了；`Box`/`Vec` 是内建泛型类型。

---

## 6. W5-W8：IR（已实现）

语义层通过旁表提供类型、绑定和布局，`IrGenerator::buildModule()` 构建内存 LLVM Module，
`generate()` 保留文本 `.ll` 输出。源变量和合流结果使用 alloca/load/store，临时值使用
SSA 名字，当前不生成 phi。基本块的最后一条必须是终止指令。

- 源 main 是 `_rx_main`；Module 只生成一个机器 `main` wrapper，返回 0。
- RV32IM/ILP32 的 triple、data layout、整数符号与 bool 转换保留在 IR 中。
- Box 的值是 `ptr`；Vec 固定为 `{ptr, i32, i32}`，大小 12、对齐 4。
- Box/Vec 操作、clone/eq 和聚合值语义已降成普通 IR；CodeGen 复用这些指令和布局。
- 外部 I/O、`__rx_alloc` 和 `memmove` 使用现有 runtime 接口，不要求释放堆内存。
- IR runner 用 Clang 接受生成的 `.ll`，再由 REIMU 执行并逐字节核对 stdout。

```bash
make test STAGE=ir FILTER=
```

本次通过 230 个源码 / 294 次运行。实现细节见 [DESIGN §13](DESIGN.md#13-llvm-ir-设计)。

---

## 7. W9-W12：CodeGen（已实现并完成本次边界验收）

实际路径为同一份内存 LLVM Module → MIR → 位置分配 → 栈帧 → RV32IM 汇编。
后端不调用 LLVM/Clang 代替指令选择、参数传递、寄存器分配或汇编输出。

| 步骤 | 当前能力 |
| --- | --- |
| C0–C3 | Module 衔接、类型/布局/操作数、ABI 与 MIR |
| C4–C6 | 全栈汇编、算术/比较/转换/控制流、寄存器及栈参数、调用与递归 |
| C7–C8 | GEP、聚合快照与间接传参/返回、既有 Box/Vec/clone/eq 的组合回归 |
| C9 | CFG 活跃性、保守闭区间、线性扫描与全栈模式、保存恢复和 spill |
| C10 | 大偏移、远控制流、真实编码检查、栈峰值、外部 ABI、全量回归与数据留档 |

C8 的能力已随 C7 的完整回归验证，无需另写容器汇编运行时。

关键约定：

- 内部聚合参数传独立副本地址，聚合返回使用隐藏首参数；外部接口遵守标量/指针 ILP32 ABI。
- 参数前八个机器位置为 a0–a7，后续位置在调用时 sp+0 起；函数栈帧始终按 16 字节对齐。
- 分配池使用 s0–s11，函数保存实际使用的 s 寄存器，scratch 与参数寄存器独立保留。
- 栈帧包含最大出参区、局部/聚合对象、spill、s 保存区和必要的 ra 槽；大偏移用 t6 展开。
- 条件分支只跨过短跳转展开；内部目标转移使用可远距离展开的 `tail`，保留 ra。
- Clang 生成 `.o` 成功仍可能留下越界跳转重定位，需要检查实际距离，并保留 REIMU 链接执行验证。
- `tail` 在这里是跳转编码方式，源码尾递归优化仍是后续任务。

```bash
# 默认 linear
make test STAGE=codegen FILTER=
# 全栈对照
make test STAGE=codegen FILTER= \
  CODEGEN='./build/rxc --stage codegen {source} --regalloc stack -o {output}'
# 生成并运行远控制流、外部 ABI、递归与大帧边界检查
python3 scripts/check_codegen_boundaries.py
```

边界脚本使用 `build/rxc`、`clang-22`、`llvm-readobj-22` 及已构建的
`target/reimu/linux/x86_64/release/reimu`。产物只留在 `target/tests/`，不增加评测 runner 的 Clang 依赖。
复用 runner 汇编的批量检查命令见 [PHASE3 实际验收记录](PHASE3.md#4-c10-实际验收记录2026-11-20)。
模块职责和算法见 [DESIGN §14](DESIGN.md#14-自研-rv32im-后端)。

---

## 8. W13-W16：Optimize（下一阶段）

以 `requirement.md` 的六项要求为准。基础寄存器分配已在 C9 完成，剩余 pass 按小步实现。
先运行 optimization 集建立当前 linear 的正确性、超时和 cycles 基线，再选一个 pass。
pass 放在 LLVM 子集 IR 或 MIR 的哪一层，应根据输入形式和变换需求决定，不先固定所有优化层次。

1. 常量传播与分支折叠，保留整数回绕、移位和有符号语义。
2. 死代码消除，依据 def/use 和内存/调用副作用保守处理。
3. 函数内联，控制递归和代码增长，保留参数求值顺序与聚合快照。
4. 源码尾递归优化，正确处理参数同时更新，改写为循环。
5. 常量除法/模优化，区分有符号/无符号，覆盖负数、INT_MIN、二次幂及修正项。
6. 寄存器分配调优：根据实际 spill 与热点数据决定是否增加区间拆分、槽位复用或更大的分配池。

每个 pass 先用小例子解释变换前后，再跑相关主题、完整 CodeGen 和 IR；影响语义接口时补语义回归。
性能比较使用同一工具链、资源限制、源码与输入，不能拿静态帧之和当动态栈峰值。

```bash
make test FILTER=official:optimization STAGE=optimization
```

runner 通过 CODEGEN 编译这些用例，不需要新增 CLI 的 optimization 阶段。
保留 `{profile}`，记录 REIMU cycles；本次 C10 尚未运行该集合，不宣称 Optimize 验收通过。

---

## 9. 每周固定动作（防翻车）

- **给助教发答疑邮件**：课程强制，即使本周没有问题也要发空记录并说明。
- **测试驱动**：改完先跑受影响子集；每天至少一次 `make test FILTER=official:semantic STAGE=semantic`（很快）。
- **自己加用例**：`tests/custom/`，文件名建议 `acc-*` / `rej-*`，runner 自动发现。
- **留证据**：`docs/DESIGN.md` 记录 IR/MIR/ABI/优化 pass 的设计与取舍，Code Review 直接用它讲。
- **AI 规范**：代码必须逐行自己写（整段 AI 生成该部分不得分）；可以用 AI 讲概念、审设计、帮定位 bug。
- **CI**：前期把 `.github/workflows/test.yml` 改名加 `.disabled` 禁用，验收前再启用。

---

## 10. 总排期表

| 周 | 里程碑 | 一句话目标 |
|---|---|---|
| W1 | 骨架 + AST 雏形 | 解析全部用例，能 dump AST |
| W2 | 名字/常量 | A 组语义用例绿 |
| W3 | 类型/控制流/结构体 | B 组绿，方法解析正确 |
| W4 | **AST 验收** | `official:semantic` 全绿 + Code Review |
| W5-6 | IR 基础 | 表达式/控制流 IR 跑通 |
| W7 | IR 高级 | 结构体/数组/Box/Vec IR 跑通 |
| W8 | **IR 验收** | `make test STAGE=ir` 全绿 |
| W9-10 | 后端基础 | 指令选择 + 调用约定 |
| W11 | 聚合与组合功能 | 聚合 ABI、GEP 与 Box/Vec/derive 既有 IR |
| W12 | **CodeGen 验收** | `make test STAGE=codegen` 全绿 |
| W13-15 | 优化 | 六项必做逐个落地并量化 |
| W16 | **Optimize 验收** | 全量测试绿 + 周期排名冲刺 |

---

## 11. 命令速查

```sh
# 构建
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build -j8

# 只跑语义（快）
make test FILTER=official:semantic STAGE=semantic
make test FILTER=official:semantic:arrays STAGE=semantic

# IR / CodeGen / 优化
make test STAGE=ir
make test STAGE=codegen FILTER=official:codegen:arrays
make test FILTER=official:optimization

# 显示每个用例
make test VERBOSE=true
# 放宽超时
make test FILTER=official:optimization COMPILE_TIMEOUT=60 RUN_TIMEOUT=30

# 构建 REIMU（CodeGen 前必须）
xmake f -y -P vendor/REIMU -m release -o target/reimu && xmake -y -P vendor/REIMU

# 规范推荐的前端独立验证（IR 阶段）
clang --target=riscv32-unknown-elf -march=rv32im -mabi=ilp32 -O0 -S student.ll -o frontend-check.s
clang --target=riscv32-unknown-elf -march=rv32im -mabi=ilp32 -O2 -fno-builtin -S runtime-example.c -o runtime.s
# 用 REIMU 一起运行 frontend-check.s 与 runtime.s 并比对输出
```

---

**下一步**：进入 Optimize，先测 `official:optimization` 的当前基线，再选择一个优化 pass。
保留 stack 模式作正确性对照，后续性能与本次 [CodeGen 基线](codegen-baseline.json) 使用一致口径。
