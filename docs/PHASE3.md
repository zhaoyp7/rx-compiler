# 阶段三（CodeGen）执行手册

> 对应第 12 周 CodeGen 验收，承接已经实现的 LLVM IR lowering。
> 目标：同一份内存 LLVM IR → 自研机器 IR（MIR）→ RV32IM 汇编 → REIMU。
> 前半部分保留分步实施参考；当前完成情况、实际命令和证据见第 4 节 C10 验收记录。
> 编译器核心代码自己写；本文给出做法、作用和验收点，不提供整段后端实现。

---

## 0. 范围与现状

### 0.1 阶段边界

按照[课程要求](requirement.md)和[后端规范](../rx-spec-zh/16-backend/16.00-backend.md)：

- 编译器必须保留有效的 LLVM IR 表示和 `.ll` 输出能力。
- 最终汇编由自研后端从 LLVM IR 生成；不能在 `--stage codegen` 中调用 Clang/LLVM 代替指令选择、调用约定处理或寄存器分配。
- Clang 可用于独立验证 IR、检查汇编语法，以及在开发环境编译 C runtime。
- 目标固定为小端 RV32IM / ILP32，运行内存 256 MiB、栈 1 MiB。
- 寄存器分配属于课程必做项，本阶段安排基础版本；内联、常量传播、死代码消除、尾递归和常量除法优化留给下一阶段。

本阶段继续使用既有结构体、数组、Box、Vec 布局、函数命名和 runtime 接口。
Box/Vec、clone/eq 已经降成普通 LLVM IR，后端应编译这些指令，不另写一套 AST
容器 lowering 或类型化汇编运行时。

早期的“AST/HIR → MIR”和“Box/Vec/derive 运行时汇编”设想已在总计划中更新。
实际采用下图的衔接方式，复用前端已构建的内存 Module。

```text
.rx → ANTLR → AST → SemanticAnalyzer
                         │
                         ▼
                  IrGenerator 构建 Module
                         │
              ┌──────────┴──────────┐
              ▼                     ▼
       LLVM 文本输出           自研 CodeGenerator
              │                     │
             .ll              类型/操作数解码
              │                     │
     Clang（独立验证）         MIR + ABI lowering
              │                     │
              │              栈分配 / 寄存器分配
              │                     │
              │               RV32IM 文本输出
              ▼                     ▼
             .s                    .s
              └──────────┬──────────┘
                         ▼
                 runtime.s + REIMU
                         │
                         ▼
                 与期望 stdout 比对
```

### 0.2 编写本计划时的仓库现状（历史起点）

以下描述初始状态，当前状态见第 4 节；不代表这些接口仍未实现。

| 项目 | 现状 | 对后端的影响 |
| --- | --- | --- |
| `IrGenerator::generate(std::ostream&)` | 函数内创建 Module 并直接输出 | 先分离构建和打印，供两个阶段共用 |
| `Module` | 命名类型和函数 vector 为 private | 增加只读遍历接口 |
| `Instruction` | 有种类枚举，但类型和操作数仍是字符串 | 增加受限的类型、操作数解码层 |
| 函数参数和返回 | 保留 LLVM first-class aggregate | 在后端明确聚合值的机器级传递方式 |
| 控制流 | 使用 alloca 合流，没有 phi | 初版无需实现 phi 消除 |
| `--stage codegen` | 参数解析已接受，main 尚未处理 | 接输出路径、诊断和后端调用 |
| `config.mk` | `CODEGEN` 为空 | 接入自研后端后填写 |
| runtime | BUILD 复制已提交的 `runtime/runtime.s` | 保持 OJ 构建不依赖 clang-22 |
| `docs/DESIGN.md` §13 | 已记录 IR 设计与后端衔接 | 实施前阅读，完成后补后端章节 |

当前 LLVM 指令种类：

```text
RET CALL ALLOCA LOAD STORE BINARY ICMP CAST BR UNREACHABLE GEP
```

不需要实现完整 LLVM 文本解析器。后端直接消费内存 Module，只解析当前表示中
已有的类型和带类型操作数；遇到不支持的形式必须给诊断并退出 1。

### 0.3 测试合同与数量

```make
CODEGEN = ./build/rxc --stage codegen {source} -o {output}
```

CodeGen 的 `{output}` 必须是汇编文件。现有 runner 直接将它和 `{runtime}` 交给
REIMU，**不会替 CodeGen 调 Clang 检查汇编**；Clang 汇编语法检查需单独执行。

编写本计划时，按 manifest 静态统计：

| 测试来源 | 源用例数 | 运行输入输出组数 |
| --- | ---: | ---: |
| `official:codegen` | 60 | 115 |
| `custom:codegen` | 170 | 179 |
| 合计 | 230 | 294 |
| `official:optimization`（下一阶段测试来源） | 13 | 39 |

语义用例为官方 236、自定义 124。数量是仓库清单统计，**不是本次测试通过结果**；
后续新增用例后，以实际 runner 输出为准。交接文档中的自定义 122 已不是当前数量。

注意不带 FILTER 的 `make test STAGE=ir` 现在会覆盖官方和自定义运行用例，不能再
将它的目标写成只有 60/115。官方阶段规模用 `FILTER=official:codegen` 单独确认。

### 0.4 阅读清单

| 材料 | 关注点 |
| --- | --- |
| [后端规范](../rx-spec-zh/16-backend/16.00-backend.md) | LLVM IR 要求、外部 ABI、布局、入口、资源限制 |
| [IR 设计](DESIGN.md#13-llvm-ir-设计) | 类型映射、临时量、按值语义、Vec、clone/eq、已知限制 |
| [阶段二](PHASE2.md) 的 I8 | IR 独立验证与回归方法 |
| `src/ir/ir.h`、`ir.cpp` | 指令字段的实际含义、Module 校验和输出 |
| `src/ir/builder.cpp`、`type.cpp` | CALL/GEP/CAST 编码、类型声明、入口 alloca |
| `src/ir/generator.cpp` | 实际发出的指令组合、聚合快照和 runtime 调用 |
| `scripts/test.py`、`config.mk` | CodeGen 与 IR 路径区别、FILTER、日志和 runtime |
| [自定义测试说明](../tests/custom/README.md) | bool ABI、求值顺序、递归 clone、聚合与容器边界 |
| `vendor/REIMU` README/docs | 本地固定版本支持的指令、伪指令、重定位与调试方式 |

外部 ABI 的最终实现需对照课程固定版本的 RISC-V ELF psABI，指令语义对照课程
固定的 RV32IM 规范。本文选定的私有聚合约定只适用于自研后端生成的内部函数。

### 0.5 周安排和依赖

| 周 | 任务 | 里程碑 |
| --- | --- | --- |
| W9 | C0 基线；C1 模块接口；C2 类型；C3 MIR；C4 最小后端 | 自研汇编输出 `42` |
| W10 | C5 标量与控制流；C6 完整标量调用约定 | 算术、循环、递归、跨调用存活、栈参数 |
| W11 | C7 聚合值/GEP；C8 Box/Vec/derive | 朴素后端覆盖全部运行功能 |
| W12 | C9 寄存器分配；C10 边界与验收 | CodeGen 全量通过，IR/语义无回归 |

```text
C0 → C1 → C2 → C3 → C4 → C5 → C6 → C7 → C8 → C9 → C10
```

C3 先确定完整调用约定，C4 只实现最小调用子集，C6 和 C7 再逐步补齐。
这样可以尽早运行程序，同时避免聚合参数加入时重做接口。

---

## C0 确认基线与工具链

**为什么先做**：IR 是定位后端错误的独立参照；先证明当前前端能产生正确程序。

1. **记录当前提交和工作区**
   - 做法：查看 `git status --short`、`git log -5 --oneline`，记录实际分支和提交。
   - 作用：后续发现回归时能区分既有问题和后端引入的问题。
   - 注意：不清理或提交 `vendor/REIMU`，不使用 `git add .`，不带入 I3–I7 临时计划。

2. **跑当前构建和回归**
   - 做法：运行下列命令，记录真实数量与失败日志，不照抄历史通过结果。
   - 作用：建立 CodeGen 开发前的验收基线。

   ```bash
   cmake --build build -j8
   git diff --check
   make test STAGE=ir
   make test FILTER=official:semantic STAGE=semantic
   make test FILTER=custom:semantic STAGE=semantic
   ```

3. **确认本地工具可用**
   - 做法：检查 `clang-22 --version`、`xmake run -P vendor/REIMU reimu --help`；
     检查 BUILD 留下 runtime 汇编，且 runtime 没有 main。
   - 作用：区分编译器错误与执行环境错误。
   - 注意：REIMU 已能运行时不必重新配置构建；需要时沿用本仓库已有构建说明。

**验收**：

- [ ] 当前 IR、官方/自定义语义结果已记录，失败已定位或解决。
- [ ] Clang 和 REIMU 可在开发环境使用，runtime 符号无重复。
- [ ] 后端开发从可追溯的提交开始；创建分支按当前 Git 工作流执行。

---

## C1 分离内存 Module 构建与 LLVM 文本输出

**为什么做**：IR 与 CodeGen 必须使用同一份前端 lowering，保持语义和布局一致。

1. **提取模块构建接口**
   - 做法：将 `generate()` 中“创建类型、声明、派生函数、源函数和 wrapper”的部分
     提取为 `buildModule(...)` 一类接口，明确失败返回及 Module 的所有权。
     `generate(out)` 保留为“构建 → validate → print”的兼容入口。
   - 作用：`--stage ir` 打印 Module，`--stage codegen` 把它交给后端。
   - 注意：不在这一步调整表达式 lowering、求值顺序或容器策略。

2. **开放只读遍历**
   - 做法：为 Module 增加命名类型和函数的 const 访问器；后端遍历函数、块和指令。
   - 作用：后端不依赖私有容器，也不必先打印 `.ll` 再解析。

3. **检查生命周期和指针稳定性**
   - 做法：保留 derive 的预留容量和两阶段构建；记录构建时保存的 `Function*`
     只在其有效阶段使用。模块交给后端后不再边遍历边追加函数。
   - 作用：避免 vector 扩容使辅助函数指针失效。
   - 注意：若解码结果引用 Module 或语义旁表，所有者必须活到汇编生成结束。

**验收**：

- [ ] IR CLI 和 `.ll` 行为保持一致，全量 IR 回归通过。
- [ ] 调试工具可枚举 Module 的类型、函数、基本块和指令。
- [ ] CodeGen 能取得同一份已校验 Module，没有第二套 AST lowering。

---

## C2 建立类型布局与操作数解码层

**为什么做**：字符串字段适合输出 LLVM 文本，但不能直接用字符串长度或逗号切分
来决定机器布局、寄存器类型和 GEP 偏移。

1. **限定类型集合**
   - 做法：覆盖 `void/i1/i8/i32/ptr`、`[N x T]` 和 Module 中的命名结构体。
     数组类型递归解码，命名类型按名字查表；只支持前端实际生成的形式。
   - 作用：为栈对象、聚合复制和 GEP 提供统一的 size、align、stride、field offset。
   - 注意：`ptr` 不携带目标类型；GEP 的 `Instruction::type` 才是本次寻址的源元素类型。

2. **统一布局查询**
   - 做法：整数/指针按目标布局计算；字段逐个对齐，结构体末尾补齐，数组步长为元素
     分配大小。对照语义层布局和 `TypeMapper`，避免两侧各自猜测。
   - 作用：确保 bool 字段、嵌套数组、Vec、带 padding 结构体的机器地址正确。

   | IR 类型或对象 | 数据大小 / 对齐 | 后端初版处理 |
   | --- | --- | --- |
   | `i1`、`i8` 内存对象 | 1 / 1 | 字节读写；i1 保留最低一位 |
   | `i32`、`ptr` | 4 / 4 | 字读写 |
   | 标量 SSA spill 槽 | 计划统一用 4 / 4 | 与源内存对象的大小分开 |
   | `[N x T]` | `N * size(T)` / `align(T)` | 保留完整聚合存储 |
   | `%struct.Vec` | 12 / 4 | data、len、cap 偏移为 0、4、8 |
   | `void` | 无数据 | 不产生寄存器结果或数据槽 |

3. **解码带类型操作数**
   - 做法：将 SSA/参数引用、整数立即数、`true/false`、`null`、基本块和函数引用
     区分为结构化对象。CALL 参数和 GEP 索引先读完整类型，再读值，支持类型中的空格和嵌套数组。
   - 作用：例如 `[3 x i32] %t1` 不会被错误地按第一个空格拆开。

4. **形成明确的校验边界**
   - 做法：检查值定义和类型、callee 签名、分支目标、GEP 索引结构及类型存在性；
     诊断包含函数、块和指令位置。允许合法的前向函数调用。
   - 作用：将未知指令、缺失符号和畸形操作数停在后端入口，防止生成貌似成功的空实现。
   - 注意：当前 `Module::validate()` 主要检查基本结构，不能代替这些检查。

**验收**：

- [ ] 嵌套数组、结构体 padding、bool 和 Vec 布局与前端一致。
- [ ] CALL、CAST、GEP 字段的实际编码均可解释，没有通用 `.ll` 解析器依赖。
- [ ] 不支持的类型/指令给出明确诊断并退出 1。

---

## C3 定义 MIR 和调用约定

**为什么做**：栈分配、指令选择和后续寄存器分配需要一个能表达定义、使用、调用
破坏和栈对象的机器表示；LLVM first-class aggregate 也需要机器级承载方式。

### C3.1 MIR 的最小职责

建议在 `src/codegen/` 下按职责逐步添加文件，文件名可随实现调整：

| 职责 | 保存或处理的内容 |
| --- | --- |
| 后端入口 | Module 校验、函数遍历、各步骤调度、诊断 |
| 类型与解码 | LLVM 子集类型、布局、值标识和签名 |
| MIR | 函数、基本块、虚拟寄存器、栈对象、指令和 def/use |
| 指令选择 | LLVM 指令到机器操作；保留未决栈索引 |
| ABI lowering | 参数、返回、调用破坏、聚合间接传递 |
| 栈帧和分配 | 槽位、保存寄存器、最大出参区、最终偏移 |
| 汇编输出 | 符号、立即数展开、分支范围处理、指令文本 |

- 普通标量值使用虚拟寄存器；`alloca` 使用有大小和对齐的栈对象。
- 聚合 SSA 值使用保存快照的独立存储；它的“承载地址”是后端概念，不能当作源级引用。
- MIR 指令要列出 def/use、内存读写、副作用、终止属性；CALL 还要记录参数、返回值、隐式寄存器破坏。
- 初版可以保留 Copy、FrameAddress、AggregateCopy、Call、Return 等伪操作，最终输出前全部展开。
- 不支持的 LLVM 指令不能被忽略；初版没有 phi，后续若引入 phi，需要同步补消除步骤。

### C3.2 选定内部 ABI

以下为本计划推荐的初版私有约定，实施时记录到 `docs/DESIGN.md`；同一程序中的
普通函数、方法、derive 辅助函数必须一致。`.ll` 仍保持既有聚合签名，不改成指针签名。

| 内容 | 内部机器约定 |
| --- | --- |
| 整数、指针、bool 参数 | 每个占一个 32 位参数位置；bool 规范化为 0/1 |
| 聚合参数 | 调用者准备独立的值副本，传其地址，占一个参数位置 |
| 前 8 个机器参数位置 | 顺序放入 `a0`–`a7` |
| 其余参数位置 | 从调用时 `sp + 0` 开始，每个位置 4 字节 |
| 标量返回 | `a0`；bool 返回 0/1 |
| unit 返回 | 不使用返回值寄存器 |
| 聚合返回 | 调用者准备返回对象，隐藏指针占第一个参数位置，其余参数顺移 |
| 栈与保存规则 | sp 保持 16 字节对齐，恢复 sp 和用到的 callee-saved 寄存器 |

聚合参数的调用者副本在整个调用期间有效；被调者入口将其复制为自己的参数值存储，
随后按既有 IR 执行。不能因为机器上传地址就允许 callee 改写调用者的原值。
初版可保留多次复制，后续确认别名和存活关系后再优化。

隐藏返回指针需要保存到可跨调用存活的位置；递归函数不能假定它一直留在 `a0`。
返回对象与实参副本分开分配，保持返回前仍然可观察的参数值。

### C3.3 外部边界

- `main`、I/O、`__rx_alloc`、`memmove` 等外部边界遵守课程 ILP32 psABI。
- 当前外部调用均为标量/指针接口；内部聚合私有约定不能用来解释任意 C 聚合 ABI。
- 源 `main` 和机器 `main` 沿用 Module 中已有 wrapper，后端只编译一次，不重复补入口。
- `a0`–`a7`、`t0`–`t6` 和 `ra` 不能被当成跨外部调用自动保持的存储。
- 预留独立 scratch 寄存器处理 spill、地址和长指令展开；不要把所有临时寄存器都交给分配器。
- 不使用 `gp/tp` 作为普通可分配寄存器。

**验收**：

- [ ] 通过临时检查或调试器能辨认 MIR 的源函数、块、def/use 和栈对象，不要求保留专用输出函数。
- [ ] 标量、聚合、隐藏返回指针及外部调用约定已写定。
- [ ] CALL 的副作用和寄存器破坏可供后续分配器使用。

---

## C4 栈帧、汇编输出与最小闭环

**为什么做**：先验证自研后端确实能生成可执行汇编，再扩大支持的指令范围。

1. **实现全部标量值落栈的基线**
   - 做法：为虚拟标量值分配 4 字节槽位；每条计算指令前装入 scratch，之后存回槽位。
     常量可直接装载，alloca 的地址按栈对象计算。
   - 作用：先获得容易追踪的正确实现，为寄存器分配保留对照路径。

2. **统一计算固定栈帧**
   - 做法：收集源 alloca、SSA spill、聚合快照/返回对象、实参副本、保存区和最大栈出参区；
     完成 ABI 和复制展开后，最终定偏移并将总大小向上取整到 16 字节。
   - 作用：循环中的 alloca 不反复改变 sp；调用点的出参区不会与局部对象重叠。
   - 注意：进入函数后的固定 sp 与入口 sp 相差整个帧大小；callee 栈入参应从入口 sp
     定位。初版可使用固定 sp，也可保留帧指针，但全函数必须使用一致的基准。

3. **实现序言、统一尾声和最小调用**
   - 做法：分配帧、保存 ra 及实际使用的保存寄存器；所有 ret 跳到尾声，恢复后返回。
     支持 wrapper 到 `_rx_main` 的调用，以及单个 i32 参数的 `println_i32` 外部调用。
   - 作用：跑通入口、调用、输出和正常退出。

4. **实现汇编基本输出和 CLI**
   - 做法：输出代码段、函数对齐、全局 main 和函数唯一标签。块标签必须带函数标识，
     不能让多个函数共用 `entry`。接入 `main.cpp` 的 CodeGen 分支和 `config.mk` 的 CODEGEN。
   - 作用：使 runner 能直接运行后端产物。
   - 注意：`-o` 缺失、文件打开/写入失败、后端失败均退出 1；成功写完且 flush 成功才退出 0。

最小程序：

```rust
fn main() {
    println_i32(42);
}
```

先保存为临时源码，通过两个阶段分别生成 `.ll` 和 `.s`，验证输出为 `42\n`。
需要加入长期回归时，再按 schema 放入 `tests/custom/codegen/`；不必等待完整 builtin-io
主题通过才认定这个最小里程碑完成。

**验收**：

- [ ] `--stage codegen` 直接生成汇编，编译过程不调用 Clang 生成程序代码。
- [ ] 自研汇编经 Clang 汇编检查、REIMU 执行，输出 `42`，机器 main 返回 0。
- [ ] 程序和 runtime 各自的符号只定义一次，跨函数块标签不冲突。

---

## C5 标量指令选择、寻址和控制流

**为什么做**：先覆盖普通算术和控制流，再用同一套机制编译容器循环与 derive 函数。

1. **整数与比较**
   - 做法：按 LLVM opcode 选择 RV32IM 指令，不在后端重新推导源类型的有符号性。
   - 作用：前端已经通过 `sdiv/udiv`、`ashr/lshr`、比较谓词表达所需语义。

   | LLVM 操作 | 后端处理重点 |
   | --- | --- |
   | add/sub/mul、and/or/xor | 32 位回绕，结果低位符合源语义 |
   | sdiv/udiv、srem/urem | 分别选择 div/divu、rem/remu |
   | shl/lshr/ashr | 分别选择 sll/srl/sra；保留前端已有的移位掩码 |
   | eq/ne、带符号和无符号比较 | 生成规范化 0/1；严格区分有无符号 |
   | zext/trunc，后续若有 sext | 按源/目标位宽处理；trunc 到 i1 取最低位 |
   | i1/i8 load/store | 使用字节访问；SSA spill 槽仍可用字访问 |
   | i32/ptr load/store | 使用字访问，地址和对齐来自布局 |

2. **立即数与大偏移**
   - 做法：32 位常量统一装载；不能放入 12 位有符号立即数的栈偏移/帧大小，通过 scratch
     构造地址或大小后再操作。具体伪指令和展开形式以固定 REIMU 支持情况为准。
   - 作用：避免小程序通过，大栈帧或高位常量失败。
   - 注意：不能只修 load/store，序言、尾声、FrameAddress 和栈出参也要支持大偏移。

3. **分支、循环和不可达路径**
   - 做法：按 IR 基本块和 BR 生成控制流；短路和合流已经由前端完成，保留其副作用顺序。
     UNREACHABLE 使用本工具链支持的明确终止方式，不允许意外落入下个函数。
   - 作用：无需重新实现源语言 if/loop/return。
   - 注意：条件分支、直接跳转和远调用都存在编码范围限制；制定远跳转展开策略，
     最终结合 C10 大控制流检查，不能假定 REIMU 会替真实 RV32 指令修复距离。

**验收**：

- [ ] 整数、布尔、cast、移位和复合赋值运行正确。
- [ ] if/loop/while、短路、break/continue/return、跨块结果均运行正确。
- [ ] 常量的最高位、字节槽和超过 12 位的偏移有针对性覆盖。

```bash
make test FILTER=official:codegen:integer-arithmetic,official:codegen:shifts,official:codegen:casts-and-literals STAGE=codegen
make test FILTER=official:codegen:boolean-and-short-circuit,official:codegen:loops-and-jumps,official:codegen:blocks-if-and-never STAGE=codegen
```

主题用例可能组合尚未实现的调用或聚合功能；阶段性失败按缺失指令归因记录，不绕过函数体。

---

## C6 完整标量调用、递归与外部 ABI

**为什么做**：跨调用值存活、参数搬运和栈参数是朴素后端和寄存器分配共同依赖的基础。

1. **入口参数与调用结果**
   - 做法：入口立即把参数保存到稳定位置；调用后将返回值从 a0 保存到自己的结果位置。
     第九个及以后的机器参数使用 C3 约定的栈出参区。
   - 作用：函数内部继续调用其他函数时，原参数和结果不会被覆盖。

2. **准备完整调用现场**
   - 做法：实参值按 IR 既有求值顺序产生，在 call 点从稳定位置装入寄存器/栈。
     预留最大出参区，保持调用时 sp 对齐。未来分配到物理寄存器后，参数搬运须处理循环依赖。
   - 作用：避免把 `f(b, a)` 等参数交换写成互相覆盖，也保证递归和嵌套调用正确。

3. **实现完整返回和寄存器保存规则**
   - 做法：覆盖 void/i32/ptr/i1 返回；ra、隐藏返回指针和其他跨调用存活值放在稳定位置。
     scalar-only 阶段也要测试高参数数量和递归。
   - 作用：支持源 main 递归、方法的显式接收者和 runtime 调用。

4. **保持 runtime 构建方式**
   - 做法：BUILD 继续构建 C++ 编译器并复制 `runtime.s`；程序汇编只引用所需外部符号。
   - 作用：OJ 构建环境不需要 clang-22，运行时不能代替后端解释 IR。

**验收**：

- [ ] `builtin-io`、`calls-recursion-and-abi`、`source-main-calls`、`live-state-calls` 通过。
- [ ] 0、8、9 个及更多机器参数；递归；调用前后仍使用旧值均有运行覆盖。
- [ ] bool 参数和返回保持 0/1，内存读写不覆盖相邻字节。

```bash
make test FILTER=official:codegen:builtin-io,official:codegen:calls-recursion-and-abi,official:codegen:source-main-calls,official:codegen:live-state-calls STAGE=codegen
make test FILTER=custom:codegen:bool-abi STAGE=codegen
```

自定义 bool ABI 主题还覆盖聚合与堆内存，相关用例到 C7/C8 再要求全绿。

---

## C7 聚合值、GEP 和内部聚合 ABI

**为什么做**：LLVM 聚合 SSA 值具有值语义；把它简单替换为原对象地址会破坏按值调用、
赋值和求值顺序，必须在此阶段完整定义快照和复制。

1. **按类型解释 GEP**
   - 做法：首个索引按整个源元素类型大小缩放；后续数组索引按元素步长缩放，结构体
     常量索引查字段偏移，逐级更新当前类型。动态索引用乘法和地址加法计算。
   - 作用：同一逻辑覆盖局部结构体、数组、Vec data 指针和嵌套聚合。
   - 注意：`getelementptr [N x T], ptr p, 0, i` 与 `getelementptr T, ptr p, i`
     的索引层级不同；不能统一把每个索引乘 4。

2. **实现聚合 load/store 的快照**
   - 做法：聚合 load 在该指令位置复制内容到结果存储；以后使用该 SSA 值时读快照。
     聚合 store 从快照复制到目标。不能因源地址“暂时相同”就让 SSA 值别名原槽位。
   - 作用：后续修改原变量不会改变已经求出的参数或表达式值。

3. **实现布局感知的复制**
   - 做法：初版优先使用内联的字/字节复制，只有证明地址满足对齐时才用字访问，处理尾部字节。
     已有显式 memmove 调用继续按外部 ABI 编译；如后端新引入复制辅助调用，必须在
     栈帧/分配前暴露其破坏，不能在最终汇编输出时偷偷插入 call。
   - 作用：处理 bool 数组和带 padding 聚合，同时让分配器知道所有调用。
   - 注意：允许复制 padding，但相等比较必须沿用前端的逐字段语义，不能改成字节比较。

4. **落地内部聚合参数/返回**
   - 做法：按 C3 私有约定处理结构体、数组和 Vec；callee 在序言捕获标量/指针参数后，
     再完成聚合入口复制，避免辅助操作破坏尚未保存的参数。返回复制到保存的隐藏地址。
   - 作用：支持聚合按值参数、返回、接收者、递归和参数中的引用字段。
   - 注意：共享/可变引用字段复制的是指针；普通按值传递不能隐式做深 clone。

**验收**：

- [ ] 结构体/数组字段和索引读写、嵌套 GEP、bool padding 正确。
- [ ] callee 修改聚合参数不污染 caller；聚合返回和后续调用不会覆盖先前结果。
- [ ] 隐藏返回指针加显式参数跨过第 8 个参数位置的边界有覆盖。
- [ ] 临时量、引用 coercion、接收者只求值一次等现有 IR 行为被保留。

```bash
make test FILTER=official:codegen:arrays,official:codegen:structs-and-fields,official:codegen:aggregate-arguments-and-reference-fields STAGE=codegen
make test FILTER=official:codegen:methods-and-self,official:codegen:reference-coercions,official:codegen:reference-lub STAGE=codegen
make test FILTER=custom:codegen:bool-abi,custom:codegen:evaluation-order,custom:codegen:array-methods STAGE=codegen
```

---

## C8 Box、Vec、clone/eq 和组合功能

**为什么做**：验证普通指令选择、聚合传递和外部调用能覆盖前端已经生成的复杂程序。

1. **编译既有分配和移动逻辑**
   - 做法：按普通 CALL 编译 `__rx_alloc(i32 size, i32 align)` 和
     `memmove(ptr dst, ptr src, i32 bytes)`。Box 是 ptr，Vec 是 12 字节聚合。
   - 作用：既有 Vec push 扩容、remove 重叠移动和 bool 元素步长无需重新实现。
   - 注意：不要求 free；保留 null/零长路径的分支，不额外发出无效的元素访问。

2. **编译派生函数与递归**
   - 做法：将 `_rx_clone_S`、`_rx_eq_S` 当成普通内部函数，聚合返回应用 C7 约定。
     支持前向/相互递归调用，不在后端按结构体类型无限展开。
   - 作用：运行时按实际拥有树递归，空 Vec 等数据边界负责终止。

3. **检查组合行为**
   - 做法：依次运行 Box/Vec 基础、nested-containers、recursive-traits、综合程序和全部自定义运行主题。
   - 作用：暴露跨调用地址、聚合快照、调用破坏和容器循环组合时的错误。
   - 注意：相等比较沿用 IR 的字段/元素比较；共享引用 clone 不能变成深拷贝。

**验收**：

- [ ] `box-and-moves`、`vec-operations`、`copy-clone-and-equality`、`nested-containers`、`recursive-traits` 通过。
- [ ] 深克隆独立性、递归拥有树、remove 重叠移动和 padding 相等比较有回归覆盖。
- [ ] 全部 IR 指令种类和实际生成的类型组合均已支持。
- [ ] 朴素全栈后端通过官方和自定义 CodeGen；如遇资源限制，先据帧大小/执行日志定位，再进入 C9 处理。

```bash
make test FILTER=official:codegen STAGE=codegen
make test FILTER=custom:codegen STAGE=codegen
```

---

## C9 基础寄存器分配

**为什么做**：降低全栈实现的访存与帧大小，并为下一阶段优化建立可复用的机器数据流。

1. **先计算 CFG 上的活跃信息**
   - 做法：按块计算 use/def，再迭代 live-in/live-out；循环回边必须进入不动点计算。
     在此基础上建立覆盖全部活跃区间的保守线性区间。
   - 作用：避免只按指令文本的“第一次定义到最后一次使用”扫描，漏掉跨块和循环存活。

2. **实施保守线性扫描**
   - 做法：初版优先从可用 callee-saved 寄存器中分配，保存/恢复实际用到的寄存器；
     寄存器不足时 spill，重写装载/存储，并保留独立 scratch。
   - 作用：简化跨调用存活处理。后续使用 caller-saved 寄存器时，再处理 call 固定位置和破坏集合。
   - 注意：若 s0 用作帧指针，应从可分配集合排除；聚合存储和地址被引用的对象暂不提升成一组寄存器。

3. **处理固定寄存器与参数搬运**
   - 做法：将调用参数、a0 返回、ra 和指令展开所需寄存器作为约束；当前只分配 s 寄存器，
     到 a 寄存器的搬运可按顺序完成。将来分配 a 寄存器时再处理并行复制。栈帧在 spill
     和保存集合确定后最终计算。
   - 作用：避免分配器输出合法，汇编展开时却覆盖仍存活值。

4. **保留全栈对照方式**
   - 做法：提供内部配置或明确的调试开关，分别生成全栈和分配后汇编；若新增 CLI 开关，
     同步参数解析与使用说明。两条路径都对照相同预期输出。
   - 作用：发现仅在寄存器分配后出现的错误，并量化 spill、帧大小和指令变化。
   - 注意：用 callee-saved 寄存器减少访存不保证每个小函数都更快，先以正确性为准。

**验收**：

- [x] 循环、分支合流、递归、连续调用和高寄存器压力均通过。
- [x] 分配前后官方/自定义 CodeGen 全绿，IR 输出路径无变化。
- [x] 通过临时检查、调试器和生成汇编可说明值分配、spill、帧大小、保存集合和每次 call 的破坏。
- [x] 记录至少一组有代表性的访存/帧大小变化，能解释分配器为何正确。

---

## C10 大边界、全量验收与文档收尾

**为什么做**：小程序通过不能证明大帧、长分支、聚合副本和实际工具链边界都满足要求。

1. **检查大帧和远控制流**
   - 做法：运行 `comprehensive-large-frame` 和其余 `comprehensive-*`；检查帧分配、保存区、
     栈入参和出参偏移。用大控制流程序验证分支/跳转范围，确认实际编码也可被 Clang 接受。
   - 作用：发现 REIMU 文本执行可能没有暴露的真实指令编码限制。
   - 注意：记录静态帧和递归叠加的栈使用；不能靠提高 1 MiB 栈限制让正式用例通过。

2. **独立检查汇编契约**
   - 做法：对生成的程序汇编使用 Clang 集成汇编器生成临时目标文件，检查全部官方和
     自定义运行源码；同时继续由 REIMU 检查解析、链接和执行。
   - 作用：两种检查共同覆盖汇编契约；单独汇编成目标文件并不验证链接或外部 ABI。

   ```bash
   # 将 <source.rx> 换成具体用例路径；以下文件位于临时目录。
   ./build/rxc --stage codegen <source.rx> -o /tmp/rx-codegen.s
   clang-22 --target=riscv32-unknown-elf -march=rv32im -mabi=ilp32 \
     -c -x assembler /tmp/rx-codegen.s -o /tmp/rx-codegen.o
   ```

   后续可将批量汇编语法检查做成独立开发脚本，默认测试 runner 不必为此新增 Clang 依赖。

3. **完整回归**
   - 做法：执行下列命令，并记录提交、命令、通过数量与日志路径。
   - 作用：证明自研后端正确且没有破坏 IR 和语义阶段。

   ```bash
   cmake --build build -j8
   git diff --check
   make test FILTER=official:codegen STAGE=codegen
   make test FILTER=custom:codegen STAGE=codegen
   make test STAGE=ir
   make test FILTER=official:semantic STAGE=semantic
   make test FILTER=custom:semantic STAGE=semantic
   ```

4. **建立优化阶段起点**
   - 做法：在资源允许时运行 `make test FILTER=official:optimization STAGE=optimization`，
     记录正确性、超时和 cycles，作为下一阶段的比较基线。
   - 作用：这些用例通过同一个 CODEGEN 命令编译，不要求新增 `--stage optimization`。
   - 注意：全栈/基础分配版本可能较慢；优化测试的性能结果不替代本阶段 CodeGen 验收。

5. **更新设计与总计划**
   - 做法：在 `docs/DESIGN.md` 增加后端章节，记录模块接口、MIR、类型/操作数、栈帧、
     内外部 ABI、聚合快照、指令选择、分配算法、远跳转和已知限制；同步 `docs/PLAN.md`。
   - 作用：Code Review 可从 LLVM IR 一直解释到具体汇编和执行结果。

6. **整理提交和验收点**
   - 做法：按可 review 的功能拆分提交，只暂存明确文件；保留 IR 与后端的回归证据。
   - 作用：使模块提取、调用约定、聚合和分配器都可以独立追溯。
   - 注意：tag 名称按课程/仓库工作流确定；执行 tag 或 push 前需用户明确确认。

**验收总表**：

| 项目 | 标准（按当前清单） |
| --- | --- |
| 官方 CodeGen | 60 个用例 / 115 组运行通过 |
| 自定义 CodeGen | 170 个用例 / 179 组运行通过 |
| 全量 IR | 官方 + 自定义 230 个用例 / 294 组运行通过 |
| 语义回归 | 官方 236、自定义 124 全通过 |
| 汇编语法 | 生成的运行用例汇编可被目标 Clang 集成汇编器接受 |
| 执行与 ABI | REIMU 接受、链接、运行，stdout 与预期逐字节一致 |
| 课程实现要求 | 程序汇编由自研后端生成，寄存器分配已实现并可解释 |
| 构建与交付 | BUILD 不依赖现场编译 C runtime；无临时计划、REIMU 杂项或运行产物误提交 |

---

## 1. 每次改动的验证范围

- 只改后端：构建、`git diff --check`、相关 CodeGen 主题；阶段合并点运行全部 CodeGen 和 IR。
- 改 Module、builder、类型表示或 generator 接口：除相关 CodeGen 外，运行全量 IR。
- 改语义接口或行为：额外运行官方和自定义语义全量回归。
- 改 ABI、栈帧或寄存器分配：运行完整 CodeGen，不能只看整数算术主题。
- 修改 runtime.c：在开发环境重新生成 runtime.s 并验证；保持预生成文件同步。
- 只改说明文档：检查 diff、引用、命令和测试数量，不将静态审阅描述成运行验证。

每个 C 的复选框只有在对应证据齐全后再勾选。避免只编译成功、不检查运行输出，
或将未实现的函数替换为空函数来凑通过数量。

---

## 2. 定位失败的顺序

1. 用同一源码运行 IR 路径。IR 也失败时，先判断前端或已有 lowering 是否有问题。
2. IR 通过而 CodeGen 失败时，查看该用例的 `.ll`、MIR 和汇编，定位最早的语义分歧。
3. 全栈通过、分配后失败时，优先检查 live-in/live-out、spill、call 破坏和参数搬运。
4. 小数据通过、大数据失败时，检查大立即数、栈偏移、分支范围、帧大小和递归栈使用。
5. REIMU 通过但 Clang 汇编失败时，检查汇编语法、重定位和真实指令的立即数/距离限制。

runner 日志位于 `target/tests/run-xxxx/NNNN/`，查看 `.command`、`.stdout`、`.stderr`；
CodeGen 路径保留 `program.s`，IR 路径保留 `program.ll` 及 Clang 生成的汇编。
需要 REIMU trace 时先查本地版本 help/docs，不猜测调试参数。

---

## 3. Code Review 准备

应能选一个实际用例解释以下问题：

- 同一份 LLVM IR 怎样进入 `.ll` 输出和自研后端？哪些表示仍是 LLVM 子集？
- 一个 alloca、标量 SSA 值和聚合 SSA 值分别住在哪里？聚合快照何时复制？
- bool 的 i1/i8 表示如何影响字段、数组和 spill 槽？
- 多级 GEP 的每一步偏移如何计算？为什么不能把数组和结构体索引都乘 4？
- 第九个参数、聚合隐藏返回指针和递归调用如何定位？
- 哪些寄存器跨 call 有效，callee-saved 保存区和栈出参区如何分开？
- 大帧、远分支和 spill 展开怎样使用 scratch，如何避免覆盖活跃值？
- 为什么 Box/Vec/clone/eq 不需要另一套源语言 lowering？
- 哪组测试证明按值参数、返回、padding 相等比较和求值顺序正确？
- 分配器怎样处理循环回边、跨块活跃和调用？与全栈基线相比改变了什么？

进入阶段四前，保留完整的正确性基线和可复现性能记录；优化应建立在这些接口和
语义约定上，逐项实现并对照官方/自定义 CodeGen 回归。

---

## 4. C10 实际验收记录（2026-11-20）

### 4.1 版本、工具与验证范围

基于 `da16bb6`（C9 线性扫描已提交），本次额外修复 backend.cpp 的四处内部目标转移：
`j` 改为可远距离展开的 `tail`。未改动前端、IR、布局、ABI 或分配算法。
Clang 为 Ubuntu clang 22.1.8，目标参数固定为
`--target=riscv32-unknown-elf -march=rv32im -mabi=ilp32`。

所有执行使用同一预构建的 REIMU，内存 256 MiB、栈 1 MiB；没有放宽资源限制。
先构建一次编译器，再在 make 中将 BUILD 覆盖为复制预生成 runtime，RUN 直接调用
同一个 REIMU 二进制，避免重复构建和并行 xmake 启动。编译器、runtime、REIMU 的
SHA256、完整性能命令和逐源码/输入数据保存于 [codegen-baseline.json](codegen-baseline.json)。

| 本次检查 | 结果 | 本地日志或产物 |
| --- | --- | --- |
| CodeGen stack | 230 源码 / 294 次运行通过 | `target/tests/run-xg_qjco7` |
| CodeGen linear | 230 源码 / 294 次运行通过 | `target/tests/run-_b4fbzhr` |
| IR | 230 源码 / 294 次运行通过 | `target/tests/run-oe2sox97` |
| Semantic | 官方 236 + 自定义 124 = 360 通过 | `target/tests/run-h5o1x3qn` |
| Clang 集成汇编器 | 修复后两模式共 460 份程序汇编通过 | `target/tests/c10-validation-_w5ze65p/repro-assembly` |
| 本地控制流重定位 | 460 份目标文件的 BRANCH/JAL/CALL_PLT 距离检查通过 | 同上 `assembly-summary.json` |
| Runtime 汇编 | 已提交的 runtime/runtime.s 通过相同目标的 Clang 汇编检查 | `target/tests/c10-validation-_w5ze65p/runtime-check` |
| 额外边界执行 | 两种模式共 14 次执行通过，原程序输出不变 | `target/tests/c10-validation-_w5ze65p/boundaries` |

CodeGen 每种模式均包括官方 60 个源码 / 115 次运行、自定义 170 个源码 / 179 次运行。
语义回归在远跳转修复前执行；此后只改了 CodeGen 的汇编输出，不涉及语义路径。
临时日志与生成的大测试不入库；本节及 JSON 保存可追溯的结果与命令。

### 4.2 真实编码与远控制流问题

首先复用 C9 生成的两模式 460 份汇编，全部可被 Clang 汇编；随后用合法 Rx 源码
生成一个含 70000 次 print_i32 调用的大循环，发现原来的 `j` 在早返回和跨循环体转移
处超过 JAL 距离范围。Clang 仍能输出带重定位的 `.o`，但 REIMU 实际链接失败。

因此修复 Jump、Return 和 Branch 的两条目标转移，统一使用 `tail label`。该伪指令
保留 ra，远距离可展开为使用 t1 的 auipc/jalr；t1 未参与寄存器分配。原先的条件
beq 只跨过一个目标转移展开，仍在短分支范围内。这里没有实现源码尾递归优化。

修复后重新生成并检查全部 460 份汇编，统计到同节本地控制流重定位：BRANCH 1218 个、
JAL 0 个、CALL_PLT 6406 个，最大本地跨度 740350 字节。每条位移按对应编码范围检查，
不能将不同指令统一套用 JAL 限制。外部调用不由本地符号距离检查推断最终地址。

额外大循环的最大本地控制流跨度为 stack 3067974 字节、linear 1400370 字节，均超过
JAL 范围。两模式分别实际运行三个输入：负数早返回、零跳过循环、正数执行循环体并
回跳，再退出输出 7；全部链接、运行及输出检查通过。

本次覆盖了 Clang 集成汇编编码、本地重定位距离及 REIMU 实际链接执行，没有额外
进行完整 ELF 程序链接或硬件运行。

### 4.3 大栈帧、递归与外部 ABI

大帧复用 `comprehensive-large-frame`；最大全栈函数帧 119168 字节，linear 为 50736
字节，均覆盖 12 位立即数无法直接表达的栈调整、对象地址和保存/溢出槽访问。
这些汇编已通过 Clang 编码检查和 REIMU 运行，不新增重复的偏移检查框架。

递归栈峰值采用仅用于开发检查的汇编插桩：记录生成程序和 runtime 固定帧分配后的
最低 sp，与入口 sp 比较；不修改编译器或 REIMU。下表包含目标程序/runtime 的可见帧，
不包含 REIMU 宿主内部栈；不计测量入口额外的 16 字节观察帧，检查预算时已补上。

| 边界程序 / 输入 | stack 峰值（字节） | linear 峰值（字节） |
| --- | ---: | ---: |
| 自定义递归，n=64，各层保留 `[i32; 128]` | 206992 | 102992 |
| 官方 live-state-calls，deep 输入 | 19440 | 4544 |
| 官方 comprehensive-large-frame | 119200 | 50768 |

这是指定输入的实际峰值，不是任意递归深度的资源保证。三组两模式均在 1 MiB 栈内，
输出与未插桩程序一致。插桩后的 cycles 不用于性能对比。

外部 ABI 另用手写 ILP32 caller 调用真实编译的 13 参数标量函数：a0–a7 与 5 个栈参数
共同求和应返回 91，全部 s0–s11 放入独立哨兵，检查调用后均保持，sp 恢复且按 16
字节对齐。两模式均通过。完整 CodeGen 回归继续覆盖 runtime I/O、分配、memmove、
聚合隐藏返回指针、跨第八参数边界及调用前后的活跃值。

### 4.4 性能对照

相同编译器、runtime、REIMU、源码和输入下，分别使用 stack/linear 执行全部 294 组
输入。使用未插桩的 runner profile，所有输出按预期逐字节匹配。

| 指标 | stack | linear | 降幅 |
| --- | ---: | ---: | ---: |
| 动态访存指令 `# mem` | 689415 | 222602 | 67.71% |
| REIMU 总 cycles | 45479414 | 15835198 | 65.18% |
| 最大单函数静态帧（字节） | 119168 | 50736 | 57.42% |
| 全部函数静态帧之和（字节） | 223648 | 91536 | 59.07% |

`# mem` 是动态 load/store 指令数，不是传输字节数，也不包含 libcMem 在模拟器内部完成的内存操作；
cycles 是 REIMU 模拟计数。静态帧之和只用于比较槽位开销，不代表最大动态栈使用。
四处远跳转修复没有改变这批已有用例的性能统计。

代表数据：

| 用例 / 输入 | 函数静态帧 stack → linear | 访存 stack → linear | cycles stack → linear |
| --- | ---: | ---: | ---: |
| loop-state-merges / all-edges | 800 → 160 | 43137 → 14317 | 2781748 → 966114 |
| live-state-calls / deep | 2240 → 496 | 188541 → 78667 | 12241943 → 5269300 |
| comprehensive-large-frame / long-branch | 119168 → 50736 | 45342 → 6825 | 3117583 → 575517 |

完整逐用例数据与版本指纹见 [codegen-baseline.json](codegen-baseline.json)。
这份数据是 CodeGen 集合基线，本次没有运行 official:optimization 集合，不能据此
宣称完成 Optimize 验收或推断其性能。

### 4.5 复现命令

先构建编译器和 REIMU，后者可复用当前已构建版本：

```bash
cmake --build build -j8
# 只有尚未构建 REIMU 时需要：
xmake f -y -P vendor/REIMU -m release -o target/reimu
xmake -y -P vendor/REIMU
```

本次完整 CodeGen 命令（两种模式），先构建后保持编译器不变：

```bash
for mode in stack linear; do
  make test STAGE=codegen FILTER= \
    CODEGEN="./build/rxc --stage codegen {source} --regalloc $mode -o {output}" \
    BUILD='cp runtime/runtime.s {runtime}' \
    RUN='target/reimu/linux/x86_64/release/reimu --memory=256M --stack=1M -f {output},{runtime} -o {stdout} -p {profile} 1>&2'
done
make test STAGE=ir FILTER= \
  BUILD='cp runtime/runtime.s {runtime}' \
  RUN='target/reimu/linux/x86_64/release/reimu --memory=256M --stack=1M -f {output},{runtime} -o {stdout} -p {profile} 1>&2'
make test STAGE=semantic FILTER=official:semantic,custom:semantic \
  BUILD='cp runtime/runtime.s {runtime}'
```

批量检查复用已生成的 program.s。将下面的 run 目录换为本机对应模式的实际日志目录：

```bash
python3 scripts/check_codegen_boundaries.py \
  --assembly-run target/tests/run-xg_qjco7 \
  --assembly-run target/tests/run-_b4fbzhr \
  --output-dir target/tests/c10-assembly-recheck
# 独立生成、编译和执行边界验收，并输出栈峰值汇总
python3 scripts/check_codegen_boundaries.py \
  --output-dir target/tests/c10-boundary-recheck
git diff --check
```

脚本依赖开发环境的 clang-22、llvm-readobj-22，不加入正式 CodeGen 编译路径或评测
BUILD。大源码、汇编、目标文件和插桩产物均留在 target/tests 中。
