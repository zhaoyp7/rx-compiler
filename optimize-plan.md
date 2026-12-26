# 阶段四 Optimize 实施计划

## 目标与起点

课程要求实现寄存器分配、常量传播、死代码消除、内联、尾递归优化、除法与模数优化。Optimize 正确性占总评 35%，排名占 15%，还需通过 Code Review。[课程要求](docs/requirement.md)

当前已完成 O8 SROA，接下来先做 O6.2 增强函数内联，再做 O9 SCCP。O6.2 以 O8（`f42a09e`）为对照基线，官方 Optimize 的 13 个程序、39 组输入在本地合计 **52,019,783,466 cycles**。每一步先与上一版本比较，OJ 成绩另用正式提交结果。[性能记录](docs/performance.md)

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
| O9 | 稀疏条件常量传播（SCCP） | LLVM 子集 IR | PHI 只合并可执行入边的值，恒定分支折叠后清理不可达代码 |

O2 和 O3 提供后续变换所需的清理能力。O4 直接利用 O2 暴露的常量除数，改动范围集中，先于需要改写控制流的 O5、O6。O5 先在原函数内改写入口和参数更新，O6 再处理跨函数的重命名和克隆。

O6.2 在 O8 之后开发，执行时扩展原有的 O6 内联步骤。内联把被调用函数的形参、局部槽和返回值放进调用者，O8 随后拆分符合条件的聚合槽，O7 将标量槽提升为 SSA 值，O9 再利用这些定义和 PHI 做常量传播。

最终 CodeGen 顺序为 **O2 常量传播和 O3 DCE → O5 尾递归优化 → O6 内联（含 O6.2）→ O8 SROA → O7 Mem2Reg → O9 SCCP 和 O3 DCE → MIR 降级及 O4 常量除模 → 寄存器分配、栈帧与发射**。优化后的 LLVM IR 供 Clang 独立验证，最终汇编继续由自研后端生成。[IR 数据结构](src/ir/ir.h) · [指令选择](src/codegen/lower.cpp) · [汇编入口](src/codegen/backend.cpp)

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

## O3–O9 的实现边界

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
- 用分支两侧分别赋值、循环计数器、多个回边以及 `a` 和 `b` 交换验证。再跑 `loop-state-merges` 和 O6 已内联的 `integer-mixing`，对照热点循环的标量槽读写、汇编和 cycles。[槽筛选](src/ir/optimize.cpp#L223) · [循环合流用例](tests/official/optimization/loop-state-merges/acc-rotations-swaps-and-multiple-loop-edges.rx)

### O8 聚合对象标量拆分（SROA）

- 先处理地址不外露、按常量字段或常量元素索引访问的局部 struct 和定长数组。为被访问的标量字段或元素各建一个槽，把通过 GEP 派生地址的读写重定向过去。
- 拆分前核对聚合槽的全部用途。初版保留带动态索引、逃逸地址或尚未覆盖的整对象读写。扩展到整对象复制时，保证字段值按原 IR 的值快照传递，再处理可能重叠的复制。
- 在 IR 管线中把拆出的标量槽交给 O7。用局部结构体字段和定长数组的常量索引验拆分，再用动态索引、引用传递和聚合复制验边界。`update(State)` 用于后续检查按值传参和返回的聚合开销，函数内部拆分和调用边界分别验收。[聚合快照用例](tests/custom/codegen/containers/acc-nested-aggregate-abi.rx) · [标量优化用例](tests/official/optimization/scalar-optimization/acc-scalar-optimization.rx)

### O6.2 增强函数内联（Advanced Inline）

O8 在官方用例中找到的 4 个候选槽都属于 `scalar-optimization`。主循环每轮调用 `s = update(s, i, bias)`，整个 `State` 需要跨函数传入和返回。O6.2 的目标是把这次调用展开，让 O8 能在同一个函数内追踪这些复制。[现有内联筛选](src/ir/optimize.cpp#L843) · [调用点](tests/official/optimization/scalar-optimization/acc-scalar-optimization.rx#L42)

1. **内联多基本块函数。** 保留 O6 的单块路径，扩展候选筛选和代码增长预算。在 `CALL` 处拆开调用者的基本块，给被调用函数的块标签和 SSA 结果分配新名字，再克隆指令、重定向分支。每条返回路径都跳到调用点后续代码所在的块。
2. **支持聚合参数和返回值。** 实参只求值一次，按值传入的结构体和定长数组保留独立副本。单一返回值直接替换原调用结果。多个返回路径各自把值写入同一个结果槽，在后续块开头读取，供原调用结果的用途使用。
3. **克隆聚合局部槽。** 每个内联点独立命名，地址不外露的局部槽在调用者入口分配。初始化和字段读写留在原执行路径，确保循环中的每次调用都重新初始化，修改副本不会影响原对象。
4. **接入并验收。** 沿用内联后的 O8 SROA 和 O7 Mem2Reg。用分支返回、同一函数的多个调用点和聚合复制测试控制流与副本语义。对照 O8，检查 `_rx_main` 中对 `update` 的调用是否消失、`State` 字段是否通过循环 PHI 传递，再核对官方三组输入的输出和 cycles。[聚合快照用例](tests/custom/codegen/containers/acc-nested-aggregate-abi.rx)

### O9 稀疏条件常量传播（SCCP）

- 在 Mem2Reg 之后跟踪 SSA 值和可执行的 CFG 边。值区分待分析、常量和变化值，已有整数运算、比较和转换的折叠逻辑继续复用。根据已知分支条件标记可执行边，PHI 只合并已标记入边的值。
- 让值变化和新入边都触发重新求值，直到稳定再替换常量、折叠分支。更新 PHI 的入边后接 O3，清理不可达块和无用计算。早期 O2 仍用于 O5、O6 前的常量传播和分支清理。
- 用一条入边不可达、两条可达边给出不同值以及循环回边晚到的三个例子验证。对照 O6.2 的优化 IR，检查恒定分支和无用计算的去除，同时确认活路径上的调用和可观察写入仍执行。[现有常量传播和 DCE](src/ir/optimize.cpp)

## 验证与收尾

每轮先用一个实际能触发变换的 Rx 源码对照生成物和输出，再跑目标主题。开关接通后，用相同 REIMU、运行时、输入、内存和栈限制做对照，保留 profile。例如：

```bash
make test FILTER=official:optimization:scalar-optimization STAGE=optimization \
  COMPILE_TIMEOUT=30 RUN_TIMEOUT=60 \
  CODEGEN='./build/rxc --stage codegen {source} --regalloc linear --opt off -o {output}'

make test FILTER=official:optimization:scalar-optimization STAGE=optimization \
  COMPILE_TIMEOUT=30 RUN_TIMEOUT=60 \
  CODEGEN='./build/rxc --stage codegen {source} --regalloc linear --opt on -o {output}'
```

- `off/on` 对比 O1 与累计效果。衡量单轮收益时比较上一轮和本轮的编译器，保持 runner 和选项一致。记录逐输入及总 cycles，也留意热点退化、汇编体积和编译时间。cycles 文件位于 `target/tests/run-*/optimization-cycles.json`。
- 收尾跑完整 `STAGE=codegen`、优化后的 `STAGE=ir` 和官方 `STAGE=optimization`。优化 IR 用 `IR='./build/rxc --stage ir {source} --opt on -o {output}'`。若改变语义接口，再补语义回归。用默认 CLI 验证评测的 CODEGEN 命令。[测试配置](config.mk) · [测试 runner](scripts/test.py)
- Code Review 为每项准备触发条件、变换前后、一个关键反例和实测结果。阶段结束后把正式结果追加到 `docs/performance.md`，把实现理由记录在设计文档。按 O7、O8、O6.2、O9 的开发顺序，分别核对标量槽读写、聚合字段拆分、多块内联和分支折叠，再以相同输入记录 cycles。
