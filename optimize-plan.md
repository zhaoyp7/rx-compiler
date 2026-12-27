# 阶段四 Optimize 实施计划

## 目标与起点

课程要求实现寄存器分配、常量传播、死代码消除、内联、尾递归优化、除法与模数优化。Optimize 正确性占总评 35%，排名占 15%，还需通过 Code Review。[课程要求](docs/requirement.md)

当前已完成 O13 扩展寄存器分配池（`0aaeb6c`）。官方 Optimize 的 13 个程序、39 组输入在本地全部通过，合计 **26,083,320,244 cycles**，折算得分 **0.520424**。O14 以这次提交为基线，后续每一步与上一版本比较。OJ 成绩另用正式提交结果。[性能记录](docs/performance.md#L350)

## 已完成阶段

| 开发顺序 | 目标 | 落点 | 初版验收证据 |
| --- | --- | --- | --- |
| O2 | 常量传播与分支折叠 | LLVM 子集 IR | 局部整数经过 `store/load` 后仍能传播，常量条件变为无条件跳转 |
| O3 | 死代码消除 | LLVM 子集 IR | 死分支及无用计算链消失，输入输出及可观察的写入保留 |
| O4 | 常量除法与模数优化 | IR → MIR 的指令选择 | 先消除二次幂除数的 `div/rem`，再覆盖热点的一般常量 |
| O5 | 自尾递归转循环 | LLVM 子集 IR | 自调用变回边，参数可交换，递归深度增加时栈用量保持有界 |
| O6 | 小函数内联 | LLVM 子集 IR | 热点小函数的调用点消失，实参及函数体副作用保持原顺序 |
| O7 | 标量槽提升（Mem2Reg） | LLVM 子集 IR、PHI 的 MIR 降级 | 非逃逸标量槽提升为 SSA，分支和循环边正确传值 |
| O8 | 聚合对象标量拆分（SROA） | LLVM 子集 IR | 固定布局的聚合槽拆出独立字段或元素槽，可交给 Mem2Reg |
| O6.2 | 增强函数内联（Advanced Inline） | LLVM 子集 IR | 主循环中对 `update` 的调用消失，按值传递的 `State` 副本可由 SROA 拆分并交给 Mem2Reg |
| O9 | 直接使用物理寄存器发射汇编（Register-aware Code Emission） | RV32IM 汇编发射 | 操作数和结果都在寄存器时，二元运算直接发射一条指令。溢出和调用传参仍正确 |
| O10 | 指令合并与代数化简（InstCombine） | LLVM 子集 IR | 消除 `x + 0`、`x & 0` 等冗余计算，保留产生输入值的副作用 |
| O11 | 稀疏条件常量传播（SCCP） | LLVM 子集 IR | PHI 只合并可执行入边的值，恒定分支折叠后清理不可达代码 |
| O12 | 重新物化（Rematerialization） | MIR、栈帧布局与汇编发射 | 溢出的固定栈地址和立即数在使用处重新生成，省去对应的栈读写 |
| O13 | 扩展寄存器分配池（Caller-Saved Register Allocation） | MIR 寄存器分配与调用约定 | 不跨调用的值可使用调用者保存寄存器，跨调用值和参数传递正确 |

## 后续计划

| 阶段 | 英文名称 | 中文名称 | 工作量 | 收益潜力 |
| --- | --- | --- | --- | --- |
| O14 | Advanced Linear Scan | 改进线性扫描 | 较大 | 高 |
| O15 | EarlyCSE | 公共子表达式与冗余加载消除 | 中等 | 高 |
| O16 | LICM | 循环不变量外提 | 较大 | 高 |
| O17 | Instruction Selection | 指令选择优化 | 中等 | 中高 |
| O18 | SimplifyCFG | 控制流图简化 | 中等 | 中等 |

按表中顺序开发。O14 先减少寄存器溢出造成的栈读写。O15 在已有结果仍然有效时复用它，O16 再把每次迭代都重复做的工作移到循环外。O17 改进 RV32IM 指令选择，O18 清理多余的块和跳转。工作量与收益潜力用于安排开发顺序，实际收益以逐阶段测量为准。

## 编译时的执行顺序

1. **生成 SSA。** O2 常量传播 → O5 尾递归优化 → O6 内联（含 O6.2）→ O8 SROA → O7 Mem2Reg。沿用各步已有的 O3 清理。
2. **优化 SSA。** O10 InstCombine → O11 SCCP → O15 EarlyCSE → O16 LICM → O18 SimplifyCFG。各步改写后按需调用 O3 清理死代码。`--stage ir --opt on` 输出这一阶段的 LLVM IR。[优化入口](src/ir/optimize.cpp#L2034)
3. **降到 MIR。** 保留 O4 常量除模优化和 O7 的 PHI 并行复制。O17 在降级时选择立即数形式、融合比较和条件跳转，让寄存器分配器看到最终需要的操作数。[指令选择](src/codegen/lower.cpp#L386)
4. **分配寄存器并生成汇编。** O14 改进 O1 的线性扫描，沿用 O13 的调用约束。对溢出的值应用 O12，区分需要栈槽和能重新生成的值。完成栈帧布局后，O9 直接使用已分配的寄存器，按需重建地址或常量。[线性扫描](src/codegen/regalloc.cpp#L228) · [汇编发射](src/codegen/backend.cpp)

## O2 常量传播与分支折叠

### 1. 接入最小入口

- 新建 `src/ir/optimize.h/.cpp`，先声明 `void optimizeModule(Module &module)`。给 `Module::getFunctions()` 增加可写重载，从入口逐个调用文件内的 `propagateConstants(Function &function)`，跳过声明。CMake 会发现新增源文件。
- 在 CodeGen 的 `buildModule` 成功之后、`generateAssembly` 之前接入。建议用 `--opt on|off` 做对照，CodeGen 默认 `on`，`--stage ir` 默认输出原始 IR，显式 `on` 时走 build → optimize → `Module::print`。在 `Options`、`parseArgs` 和 `main` 接线。比较时固定 `--regalloc linear`。
- 先用空 pass 和小例子验证 CodeGen 能发射汇编、IR 能输出、开关能走到预期入口。[CLI 入口](src/main.cpp) · [参数解析](src/driver.cpp) · [CMake](CMakeLists.txt)

### 2. 从块内传播开始

- 在函数内收集整数 `ALLOCA` 的结果名和存储类型。候选槽的地址只能用作直接 `LOAD` 的地址或 `STORE` 的目标。地址作为值传参或存储，以及 GEP 等派生地址用途，都让该槽退出候选。第一版处理 `i32` 与 bool 用的 `i8` 槽。
- 每块顺序扫描，用 `values` 保存已知的 SSA 常量，用 `slots` 保存候选槽的当前常量，两张表每块从空开始。`STORE` 写已知值就覆盖记录，写未知值就清除记录。`LOAD` 读已知槽时把结果记入 `values`。其它代码拿不到候选槽的地址，调用不会通过别名改写它。
- 根据 `values` 替换值操作数，计算支持的 `BINARY`、`ICMP` 与整数 `CAST`。用位宽和位模式表示常量，依据运算或谓词解释正负，保留回绕、符号和截断规则。现有 IR 已用 `and 31` 处理移位量，把这条指令一起折叠。除数为零或有符号最小值除以 -1 的情况跳过常量求值，避免在宿主 C++ 中执行未定义运算。
- 操作数遍历按指令形状区分值、类型和标签。`CALL` 实参和 `GEP` 索引带类型前缀，应只替换完整的值 token。`BR` 条件已知时，把 `{cond, thenLabel, elseLabel}` 改成 `{chosenLabel}`。O3 可以复用值操作数遍历，并清理不可达块和失去用途的定义。[Rx 运算符](rx-spec-zh/11-expressions/11.04-operator-expr.md) · [IR 生成](src/ir/generator.cpp) · [Builder](src/ir/builder.cpp) · [打印格式](src/ir/ir.cpp)

### 3. 块内版本通过后，再扩到 CFG

- 从分支收集前驱，给每块记槽的入口与出口状态。所有可达前驱出口都保证同一个常量时才能保持该事实。区分尚未传播到的边和已传播的未知值。分析迭代至稳定后再改写 IR，防止循环回边加入后推翻过早的替换。第一版沿原 CFG 保守求值即可。跨块 SSA 常量按函数内唯一的结果名传给用途，槽状态按 CFG 交汇。
- 从 `let mut x = 6; let y = x * 7; if y == 42 { ... } else { ... }` 起步。实际 IR 先存储 `6`，加载 `x` 并计算乘法，再把结果存入 `y` 的槽，于块内重新加载后比较。O2 应把比较结果传播到分支，O3 再删 else 与无用计算。
- 用两条分支都写 `6` 和分别写 `6/7` 测合流。用循环计数器测回边，用 `set(&mut x)` 测调用后读取更新值。算术至少检查 32 位回绕、有符号与无符号右移、移位量 32、bool 的 `i1/i8` 转换。
- 官方 `scalar-optimization` 有 `4 * 7 == 28`，适合验证折叠。`loop-state-merges` 用于检查循环携带值。[标量用例](tests/official/optimization/scalar-optimization/acc-scalar-optimization.rx) · [循环用例](tests/official/optimization/loop-state-merges/acc-rotations-swaps-and-multiple-loop-edges.rx)

## O3–O18 的实现边界

### O3 死代码消除

1. 从函数入口沿终结指令遍历，删除不可达块，存活块保留原有标签。
2. 按 `Instruction::result` 建立定义索引。从终结指令、调用及写内存的指令反向追踪值操作数并标记所需计算。初版可保守保留 load，先删除未标记的纯计算。调用结果无人使用时仍保留调用本身。
3. 对 O2 已筛出的非逃逸标量槽，若没有剩余读取，可删除该槽的 store 与 alloca，再清理失去用途的计算。这一步覆盖源码中的 `let unused = x * 7`。用 `get_i32()` 给死计算提供输入，确认乘法能消失而输入次数不变；另跑引用写入与聚合快照回归。[标量用例](tests/official/optimization/scalar-optimization/acc-scalar-optimization.rx) · [聚合用例](tests/custom/codegen/containers/acc-nested-aggregate-abi.rx)

### O4 常量除法与模数优化

- 在 `MirLowerer::lowerBinary` 解码右操作数之后、统一 `materialize` 之前识别常量。先做 `±1` 与二次幂。无符号用逻辑移位或掩码，有符号负数保留向零截断及余数符号，例如 `-9 / 8 == -1`、`-9 % 8 == -1`。
- 再做一般除数。使用高半乘法方案时，在 MIR 和 emitter 增加所需的 `mulh/mulhu`，把临时值交给现有分配器。按操作的 signed/unsigned 解读常量位模式，覆盖 `INT_MIN`、高位为 1 的无符号值和负除数。动态除数沿用现有指令选择。
- 用动态输入做被除数，和原始汇编在相同输入下对照输出，检查目标指令确实消失。先测 `jacobi-stencil` 的 `/8`，再测同用例的 `%1000u32` 和 `recursive-heap-tree` 的 `%997`、`%1009`。[Jacobi 用例](tests/official/optimization/jacobi-stencil/acc-jacobi-stencil.rx) · [递归树用例](tests/official/optimization/recursive-heap-tree/acc-recursive-heap-tree.rx)

### O5 自尾递归转循环

- 先匹配直接调用自身、下一条 `ret` 返回该结果的形状。`return f(...)` 的现有 lowering 可以产生这种 IR。第一版限制整数或 bool 参数及返回值，局部槽地址不外露，确保复用帧时保持对象行为。`return 1 + f(...)` 仍是普通递归。
- 新入口准备 alloca 并保存初始参数，循环头读取当前参数槽。旧入口中属于函数体的局部初始化留在循环路径。回边使用已求出的所有实参更新参数槽，再跳到循环头。bool 保持 `i1` 值和 `i8` 存储。
- 用 `f(n - 1, b, a + b)` 检查参数同时更新，再用深递归检查汇编中自调用消失、运行使用有界栈空间。若尾位置通过合流槽返回，先确认其实际生成形状，再补匹配。[函数 lowering](src/ir/generator.cpp)

### O6 小函数内联

- 先做小型单块叶函数，支持标量或指针实参，保留克隆的 load/store 顺序。需要克隆局部槽时，先限定地址不外露的槽，为每个内联点生成独立的槽名和 SSA 名称。
- 在 Module 以函数名查定义，用 CALL 已求值的实参建立形参映射，克隆指令，再将返回值接到调用结果。用小型叶函数限制避免递归展开，并为 caller 设置代码增长预算。
- 用 `f(get_i32())` 验实参只求值一次，用写引用的小函数验副作用。官方多个主题的 `next(&mut u32)` 可测热点收益。多块克隆、返回值合流、聚合参数独立副本按收益逐步扩展，再考虑内联 `scalar-optimization` 的 `update(State)`。[矩阵用例](tests/official/optimization/matrix-multiply/acc-matrix-multiply.rx) · [标量用例](tests/official/optimization/scalar-optimization/acc-scalar-optimization.rx)

### O7 标量槽提升（Mem2Reg）

- 复用 `collectScalarSlots` 筛选地址只用于直接读写的整数和 bool 槽。先做单块写后读和单次写入支配所有读取。用到某次写入的 `LOAD` 直接替换成写入值，最后清理已提升的槽及其读写。
- 再处理分支和循环。建立 CFG、支配关系和支配边界，在多条路径的定义需要合流时插入 `PHI`，沿支配树重命名。循环头分别登记初始入边和各条回边传入的值。
- 为 LLVM IR 增加 `PHI` 的表示和打印，并让 O3 识别其值用途。删除不可达块或改跳转时同步更新 PHI 的入边。后端在寄存器分配前把 PHI 降为对应入边的并行复制，必要时拆临界边，用临时值解开交换和轮换产生的复制环。
- 用分支两侧分别赋值、循环计数器、多个回边以及 `a` 和 `b` 交换验证。再跑 `loop-state-merges` 和 O6 已内联的 `integer-mixing`，对照热点循环的标量槽读写、汇编和 cycles。[槽筛选](src/ir/optimize.cpp#L228) · [循环合流用例](tests/official/optimization/loop-state-merges/acc-rotations-swaps-and-multiple-loop-edges.rx)

### O8 聚合对象标量拆分（SROA）

- 先处理地址不外露、按常量字段或常量元素索引访问的局部 struct 和定长数组。为被访问的标量字段或元素各建一个槽，把通过 GEP 派生地址的读写重定向过去。
- 拆分前核对聚合槽的全部用途。初版保留带动态索引、逃逸地址或尚未覆盖的整对象读写。扩展到整对象复制时，保证字段值按原 IR 的值快照传递，再处理可能重叠的复制。
- 在 IR 管线中把拆出的标量槽交给 O7。用局部结构体字段和定长数组的常量索引验拆分，再用动态索引、引用传递和聚合复制验边界。`update(State)` 用于后续检查按值传参和返回的聚合开销，函数内部拆分和调用边界分别验收。[聚合快照用例](tests/custom/codegen/containers/acc-nested-aggregate-abi.rx) · [标量优化用例](tests/official/optimization/scalar-optimization/acc-scalar-optimization.rx)

### O6.2 增强函数内联（Advanced Inline）

O8 在官方用例中找到的 4 个候选槽都属于 `scalar-optimization`。主循环每轮调用 `s = update(s, i, bias)`，整个 `State` 需要跨函数传入和返回。O6.2 的目标是把这次调用展开，让 O8 能在同一个函数内追踪这些复制。[现有内联筛选](src/ir/optimize.cpp#L867) · [调用点](tests/official/optimization/scalar-optimization/acc-scalar-optimization.rx#L42)

1. **内联多基本块函数。** 保留 O6 的单块路径，扩展候选筛选和代码增长预算。在 `CALL` 处拆开调用者的基本块，给被调用函数的块标签和 SSA 结果分配新名字，再克隆指令、重定向分支。每条返回路径都跳到调用点后续代码所在的块。
2. **支持聚合参数和返回值。** 实参只求值一次，按值传入的结构体和定长数组保留独立副本。单一返回值直接替换原调用结果。多个返回路径各自把值写入同一个结果槽，在后续块开头读取，供原调用结果的用途使用。
3. **克隆聚合局部槽。** 每个内联点独立命名，地址不外露的局部槽在调用者入口分配。初始化和字段读写留在原执行路径，确保循环中的每次调用都重新初始化，修改副本不会影响原对象。
4. **接入并验收。** 沿用内联后的 O8 SROA 和 O7 Mem2Reg。用分支返回、同一函数的多个调用点和聚合复制测试控制流与副本语义。对照 O8，检查 `_rx_main` 中对 `update` 的调用是否消失、`State` 字段是否通过循环 PHI 传递，再核对官方三组输入的输出和 cycles。[聚合快照用例](tests/custom/codegen/containers/acc-nested-aggregate-abi.rx)

### O9 直接使用物理寄存器发射汇编（Register-aware Code Emission）

1. 在 `AssemblyEmitter::emitInstruction` 中读取 `allocation.registers`。先改二元运算。若两个输入在 `s8`、`s7`，结果分配到 `s9`，直接发射 `add s9, s8, s7`，省去经 `t0`、`t1` 中转的三条 `mv`。
2. 仅在操作数溢出时从栈读入临时寄存器，结果溢出时再写回。覆盖两个输入同时溢出、结果也在栈上的情况。大偏移栈访问保留 `t6` 计算地址，避免覆盖尚未使用的值。
3. 再覆盖立即数、复制、栈帧地址、访存和条件分支。复制两端在同一寄存器时省略指令。调用传参、返回值和被调方保存寄存器继续遵守现有 ABI。沿用现有分配器和 PHI 降级。
4. 对照 O6.2 的 `scalar-optimization` 热循环，检查相同的优化 IR 是否生成更少的搬运指令。用 `stack` 和 `linear` 两种模式验证溢出、大栈帧和跨调用活跃值，再比较 cycles。[汇编发射](src/codegen/backend.cpp#L193) · [寄存器分配](src/codegen/regalloc.cpp) · [大栈帧](tests/official/codegen/comprehensive-large-frame/acc-large-frame-live-values.rx) · [跨调用活跃值](tests/official/optimization/live-state-calls/acc-recursive-calls-preserve-32-runtime-values.rx)

### O10 指令合并与代数化简（InstCombine）

1. 在 O7 之后扫描整数 SSA 表达式。先处理 `x + 0 → x`、`x - 0 → x`、`x * 1 → x`、`x * 0 → 0`、`x & 0 → 0`、`x | 0 → x` 和 `x ^ x → 0`。交换律只用于允许交换的运算，常量按原位宽表示。
2. 记录结果名到替代值的映射，更新普通指令和 PHI 的值操作数。让受影响的指令继续化简，直到没有新替换。两个操作数都是常量时复用 O2 的折叠逻辑，最后交给 O3 清理无用定义。
3. 用 `scalar-optimization` 的 `(k & 0) + 0` 检查整条计算链以及使用它的加法能否消失。用 `get_i32() * 0` 检查读取仍执行一次，用 `0 - x` 检查减法方向。覆盖 bool 转换和整数回绕。[标量用例](tests/official/optimization/scalar-optimization/acc-scalar-optimization.rx) · [整数折叠](src/ir/optimize.cpp#L56) · [值操作数位置](src/ir/optimize.cpp#L151)

### O11 稀疏条件常量传播（SCCP）

1. 在 O10 之后建立 SSA 定义到用途的索引，从入口开始跟踪可执行的 CFG 边。复用 O2 的 `Pending`、`Constant`、`Varying` 和整数求值逻辑。形参及无法推断的运行时结果按 `Varying` 处理。
2. 用工作表处理值变化和新增可执行边。无条件跳转直接标记目标边。条件为常量时只标记选中的边，为 `Varying` 时标记两条边，为 `Pending` 时等待条件更新。PHI 只合并可执行入边的值，即使目标块已经访问过，新到的回边也要触发重新求值。
3. 分析稳定后统一替换常量、折叠分支。调用 O3 删除不可达块并裁剪 PHI 入边，再清理无用计算。保留 O5、O6 之前的 O2，继续为尾递归消除和内联提供简化后的函数体。
4. 对照 O10 的 IR，分别验证一条入边不可达、两条可达边给出不同值、循环回边晚到后推翻初始常量。检查活路径的调用和可观察写入仍执行。[事实合并与求值](src/ir/optimize.cpp#L288) · [PHI 入边清理](src/ir/optimize.cpp#L482) · [循环合流](tests/official/optimization/loop-state-merges/acc-rotations-swaps-and-multiple-loop-edges.rx)

### O12 重新物化（Rematerialization）

1. 先处理 `FrameAddr`，再处理 `LoadImm`。在线性扫描后，为只有一次定义且已溢出的虚拟寄存器记录栈对象编号或立即数位模式。PHI 降级后同一目标可能在多条入边分别赋值，不能只凭其中一次定义决定如何重建。
2. 栈帧布局时保留原始栈对象，省去存放其地址或立即数的溢出槽。对象的最终偏移由布局决定。发射时跳过这些值原来无用的定义和写回，在使用处通过 `emitFrameAddress` 或 `li` 重建。例如，原先从溢出槽读取 `sp + 48` 的地址，改为直接发射 `addi rd, sp, 48`。
3. 覆盖 `readVReg` 和 `loadVReg` 两条读取路径，检查二元运算、复制、传参和返回。保留大偏移地址的处理，保证两个操作数同时重建时互不覆盖。普通内存读取的结果继续按原规则保存。
4. 用大栈帧、负立即数和 PHI 多定义做自测。对照 O11 的矩阵乘法内层循环，分别统计地址重载和数组元素读取，再比较官方输入的访存次数与 cycles。[MIR 指令](src/codegen/mir.h) · [地址发射](src/codegen/backend.cpp#L332) · [矩阵乘法](tests/official/optimization/matrix-multiply/acc-matrix-multiply.rx) · [大栈帧](tests/official/codegen/comprehensive-large-frame/acc-large-frame-live-values.rx)

### O13 扩展寄存器分配池（Caller-Saved Register Allocation）

1. 在现有 `s0～s11` 的基础上，先开放 `t2～t5` 给不跨调用的值。保留 `t0`、`t1` 作为发射临时寄存器，保留 `t6` 处理大偏移。继续只为实际使用的被调用者保存寄存器生成保存和恢复指令。
2. 复用 `getClobbers`，记录调用会覆盖哪些寄存器。调用前已有且调用后仍要使用的值，必须避开这些寄存器。区分调用处最后一次使用的实参、调用产生的返回值和真正跨调用的活跃值。
3. 再开放 `a0～a7`。处理函数入口接收参数、调用前传参和返回时的固定寄存器约束。覆盖实参交换、栈参数和聚合返回的隐藏地址，避免顺序搬运提前覆盖尚未读取的值。
4. 用无调用循环检查新增寄存器是否参与分配，用递归和多参数调用检查跨调用值能否保留。对照 O12 的栈读写、函数入口和出口的保存恢复开销。[调用约定](src/codegen/abi.cpp#L78) · [调用破坏集合](src/codegen/mir.cpp#L82) · [传参](src/codegen/backend.cpp#L243) · [跨调用活跃值](tests/official/optimization/live-state-calls/acc-recursive-calls-preserve-32-runtime-values.rx)

### O14 改进线性扫描（Advanced Linear Scan）

1. **活跃区间空洞。** 复用块级活跃性，从各块出口向前扫描，为每个虚拟寄存器构建多段活跃区间。扫描时区分当前活跃、暂时处在空洞中和已经结束的区间。复用寄存器前检查后续活跃段是否相交，保留 O13 的调用约束。
2. **区分读取和写入。** 为同一条 MIR 指令的输入和结果分配不同位置。输入在这里最后一次使用，且指令允许源和目标重叠时，结果可以接用它的寄存器。用双输入运算、PHI 轮换和调用返回值检查旧值是否被提前覆盖。
3. **溢出代价。** 根据循环深度和读写次数估算落栈代价，降低 O12 可重建值的保留优先级。寄存器不足时，比较当前值与可换出值的代价，优先保留循环内反复使用的值。
4. **分步验收。** 分别测量前三步对热循环栈读写和 cycles 的影响。先让同一虚拟寄存器的所有活跃段共用一个分配位置，再根据剩余溢出决定是否做活跃区间分裂（Live Range Splitting）。重点检查循环轮换和矩阵乘法内层对 `n` 的重复读栈。[区间构建](src/codegen/regalloc.cpp#L180) · [溢出选择](src/codegen/regalloc.cpp#L107) · [循环合流](tests/official/optimization/loop-state-merges/acc-rotations-swaps-and-multiple-loop-edges.rx) · [矩阵乘法](tests/official/optimization/matrix-multiply/acc-matrix-multiply.rx#L39)

### O15 公共子表达式与冗余加载消除（EarlyCSE）

1. **复用纯计算。** 在 O11 清理后复用 O7 的支配树。按指令种类、类型、运算符或谓词、操作数建立表达式表，先处理整数运算、比较、转换和 GEP。离开支配树子树时撤销该子树新增的记录，防止两条互斥分支相互引用。
2. **消除重复读取。** 先在同一基本块内跟踪地址和读取类型。地址相同、类型一致且中间没有可能改写该内存的操作时，复用上次 LOAD 的结果。遇到可能重叠的 STORE 或可能写内存的调用，清除受影响的记录。跨块复用还要证明所有到达路径都没有改写，包括循环回边。
3. **转发刚写入的值。** 对同一地址、同一类型的标量 STORE 和后续 LOAD，满足上述条件时直接使用写入值。更新普通指令和 PHI 的值操作数，显式移除已替换的冗余 LOAD，再让 O3 清理无用计算。O3 会保留部分 LOAD，单独替换用途可能仍会发射访存指令。
4. **验收。** 检查 `jacobi-stencil` 内部点计算中五次读取 `a.data` 能否合为一次，保留五个不同下标的元素读取。用别名写入、分支一侧修改、调用修改和循环回边验证失效处理。[支配树](src/ir/optimize.cpp#L1551) · [用途替换](src/ir/optimize.cpp#L1751) · [O3 根指令](src/ir/optimize.cpp#L471) · [Jacobi](tests/official/optimization/jacobi-stencil/acc-jacobi-stencil.rx#L42)

### O16 循环不变量外提（LICM）

1. **识别自然循环。** 找到目标块支配源块的回边。从回边源块沿前驱反向收集循环体，到循环头停止。合并同一循环头的多条回边，嵌套循环从内向外处理。
2. **准备循环前置块（Preheader）。** 若唯一外部前驱只跳向循环头，直接复用。否则新建前置块，重定向循环外的入边。原来从外部传入的不同 PHI 值先在前置块合流，循环头保留回边传值。改写后更新 CFG 和支配信息。
3. **按依赖顺序外提。** 操作数都在循环外可用且提前执行安全时，把整数运算和地址计算移到前置块的跳转前。再处理 LOAD，证明整个循环没有可能改写该位置的操作，并确认提前读取安全。循环可能执行零次或原指令只在部分路径上执行时，不能引入原本不会发生的非法访问或除零。
4. **验收。** 检查矩阵乘法的 `i * n` 能否移出 `k` 循环，分别统计数据指针和矩阵元素的读取次数。覆盖零次循环、条件读取、指针被更新、多入口边及多回边。对照 O15 的溢出读写，检查延长活跃区间的代价。[矩阵乘法](tests/official/optimization/matrix-multiply/acc-matrix-multiply.rx#L39) · [交换两个 Vec](tests/official/optimization/jacobi-stencil/acc-jacobi-stencil.rx#L48)

### O17 指令选择优化（Instruction Selection）

1. **选择立即数指令。** 在 `lowerBinary` 把常量放进虚拟寄存器之前，识别能用 `addi/andi/ori/xori` 的有符号 12 位立即数，以及能用 `slli/srli/srai` 的 0～31 位移量。保留 O4 的常量除模处理。超出编码范围时沿用原有路径。
2. **融合比较和分支。** 先处理同块中仅供条件跳转使用的整数比较，直接选择 `beq/bne/blt/bge/bltu/bgeu`。交换操作数或反转条件时核对真假目标。比较结果还有其他用途时保留布尔值。
3. **接入 MIR 和发射器。** 让活跃性分析能看到融合分支的两个输入，让 CFG 能正确取得两个目标。保留 PHI 边上的复制和远跳转处理。立即数不占用虚拟寄存器，溢出输入仍由发射器读取。
4. **验收。** 覆盖 `-2048`、`2047` 及其相邻越界值，移位 0 和 31，有符号与无符号比较，以及被多个位置使用的比较结果。对照 O16 的 `li`、比较指令和实际 cycles。[二元运算](src/codegen/lower.cpp#L538) · [比较](src/codegen/lower.cpp#L563) · [分支发射](src/codegen/backend.cpp#L263) · [整数混合](tests/official/optimization/integer-mixing/acc-integer-mixing.rx)

### O18 控制流图简化（SimplifyCFG）

1. 从 O16 外提后的 IR 建立前驱和后继关系。若条件跳转的两个目标相同且对应 PHI 传值一致，改为无条件跳转并同步裁剪 PHI。若 PHI 只剩一条入边且输入值不同于自身结果，用这个值替换 PHI 的所有用途。
2. 合并直连块。若 `A` 无条件跳到 `B`，且 `B` 只有来自 `A` 的一条入边，先消解 `B` 的单入边 PHI，再用 `B` 的指令替换 `A` 末尾的跳转。把后继 PHI 中来自 `B` 的标签改为 `A`。保留函数入口，跳过自环。
3. 绕过只含一条无条件跳转且目标不是自身的非入口块。将目标 PHI 中来自空块的值分配给改道的前驱。若同一前驱已有直达目标的边且两路传值不同，保留空块，以免丢失路径信息。
4. 每轮改写后更新 CFG，直到没有可简化的块，再做 O3 清理。用连续空跳转、菱形分支不同传值和循环回边交换做自测。对照 O17 的块数、跳转数和实际输出，用 LLVM 验证 PHI 的前驱及类型。[CFG 构建](src/ir/optimize.cpp#L351) · [复杂控制流](tests/official/optimization/large-control-flow/acc-large-control-flow.rx) · [循环合流](tests/official/optimization/loop-state-merges/acc-rotations-swaps-and-multiple-loop-edges.rx)

## 验证与收尾

每轮修改前保存上一版编译器，修改后先用一个能触发变换的 Rx 用例检查生成物和输出，再跑目标主题。下面以 O14 为例，两轮固定 REIMU、运行时、输入、内存、栈限制和编译选项。

```bash
# 开始修改 O14 前，在 O13 的代码上执行
cmake --build build -j8
opt_dir="$(mktemp -d /tmp/rx-opt.XXXXXX)"
cp build/rxc "$opt_dir/rxc-o13"

# 完成 O14 后，在同一个终端执行
cmake --build build -j8
run_cmd='target/reimu/linux/x86_64/release/reimu --memory=256M --stack=1M -f {output},{runtime} -o {stdout} -p {profile} 1>&2'
focus=official:optimization:matrix-multiply,official:optimization:loop-state-merges,official:optimization:graph-bfs
for compiler in "$opt_dir/rxc-o13" ./build/rxc; do
  make test FILTER="$focus" STAGE=optimization \
    COMPILE_TIMEOUT=30 RUN_TIMEOUT=120 RUN="$run_cmd" \
    CODEGEN="$compiler --stage codegen {source} --regalloc linear --opt on -o {output}"
done
```

- 固定 `--opt on --regalloc linear` 比较相邻版本。O14 和 O17 核对两版优化 IR 是否一致，另用 `--regalloc stack` 检查全栈路径。O15、O16 和 O18 分别检查重复读取、循环外提位置和 CFG 变化，使用 `opt-22 -passes=verify -disable-output` 验证优化后的 IR。
- 记录逐输入及总 cycles、访存次数、出现退化的用例、汇编体积和编译时间。日志位于 `target/tests/run-*/optimization-cycles.json` 及对应的 `run-*.profile`。[CodeGen 入口](src/main.cpp#L127)
- 收尾跑完整 `STAGE=codegen`、优化后的 `STAGE=ir` 和官方 `STAGE=optimization`。优化 IR 用 `IR='./build/rxc --stage ir {source} --opt on -o {output}'`。若改变语义接口，再补语义回归。用默认 CLI 验证评测的 CODEGEN 命令。[测试配置](config.mk) · [测试 runner](scripts/test.py)
- Code Review 为每项准备触发条件、变换前后、一个关键反例和实测结果。O14 核对区间冲突与溢出选择，O15 核对别名写入和读取失效，O16 核对提前执行的安全性，O17 核对立即数范围和分支方向，O18 核对 PHI 前驱和传值。阶段结束后把正式结果追加到 `docs/performance.md`，把实现理由记录在设计文档。
