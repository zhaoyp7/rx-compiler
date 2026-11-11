# RV32IM 汇编速查表

> 本项目：小端 RV32IM / ILP32。`d` 为目标寄存器，`a/b` 为源寄存器，`imm` 为立即数。
> `u` 表示无符号；`★` 表示伪指令，可能展开成多条真实指令。计算结果默认保留低 32 位。

## 寄存器与调用约定

| 寄存器 | 编号 | 用途 / 保存规则 |
| --- | --- | --- |
| zero | x0 | 恒为 0，写入丢弃 |
| ra | x1 | 返回地址；call 会覆盖，非叶子函数通常需要保存 |
| sp | x2 | 栈指针；保持 16 字节对齐，返回前恢复 |
| gp / tp | x3 / x4 | 保留用途，不分配给普通计算 |
| t0–t2 / t3–t6 | x5–x7 / x28–x31 | 临时值，跨 call 不保证保持 |
| s0–s1 / s2–s11 | x8–x9 / x18–x27 | callee 修改后必须恢复；s0 也可用作 fp |
| a0–a7 | x10–x17 | 前八个普通 32 位参数，跨 call 不保证保持 |

普通 32 位标量返回值放 **a0**；更多参数放栈，首个栈参数在 **入口 sp + 0**。
栈向低地址增长。聚合传参/返回另按 [PHASE3.md](PHASE3.md) 的内部 ABI 处理。

## 常量、算术与位运算

| 写法 | 含义 |
| --- | --- |
| `li d, imm` ★ | 装载 32 位常数 |
| `mv d, a` ★ | `d = a`，等价于 `addi d, a, 0` |
| `lui d, imm20` | `d = imm20 << 12` |
| `auipc d, imm20` | `d = 本条指令地址 + (imm20 << 12)` |
| `add d, a, b` / `addi d, a, imm` | 加法 / 加立即数 |
| `sub d, a, b` / `neg d, a` ★ | 减法 / 取负 |
| `mul d, a, b` | 乘积低 32 位，有无符号均适用 |
| `mulh` / `mulhu` / `mulhsu`（均为 `d, a, b`） | 乘积高 32 位：有符号×有符号 / 无符号×无符号 / 有符号×无符号 |
| `div d, a, b` / `divu d, a, b` | 有符号 / 无符号除法；有符号商向零截断 |
| `rem d, a, b` / `remu d, a, b` | 有符号 / 无符号余数；有符号非零余数与 a 同号 |
| `and` / `or` / `xor`（均为 `d, a, b`） | 逐位与 / 或 / 异或 |
| `andi` / `ori` / `xori`（均为 `d, a, imm`） | 对应的立即数形式 |
| `not d, a` ★ | 全部位取反，等价于 `xori d, a, -1` |
| `xori d, a, 1` | a 已为 0/1 时，做布尔取反 |
| `sll` / `srl` / `sra`（均为 `d, a, b`） | 左移 / 逻辑右移补 0 / 算术右移补符号位 |
| `slli` / `srli` / `srai`（均为 `d, a, shamt`） | 对应的立即数移位形式 |

## 比较结果：0 或 1

| 目标 | 写法（多条指令用分号分隔） |
| --- | --- |
| 有符号 `a < b` / 无符号 `a < b` | `slt d, a, b` / `sltu d, a, b` |
| 有符号 `a < imm` / 无符号比较 | `slti d, a, imm` / `sltiu d, a, imm` |
| 有符号 `a > b` | `slt d, b, a` |
| 有符号 `a >= b` / `a <= b` | `slt d, a, b; xori d, d, 1` / `slt d, b, a; xori d, d, 1` |
| `a == b` / `a != b` | `xor d, a, b; seqz d, d` / `xor d, a, b; snez d, d` |
| `a == 0` / `a != 0` | `seqz d, a` ★ / `snez d, a` ★ |

无符号的 `>`、`>=`、`<=` 把对应组合中的 slt 换成 sltu。

## 内存访问与地址

| 写法 | 含义 |
| --- | --- |
| `lw d, off(a)` / `sw b, off(a)` | 从地址 a + off 读 4 字节 / 写入 b 的低 4 字节 |
| `lb d, off(a)` / `lbu d, off(a)` | 读 1 字节，符号扩展 / 零扩展 |
| `lh d, off(a)` / `lhu d, off(a)` | 读 2 字节，符号扩展 / 零扩展 |
| `sb b, off(a)` / `sh b, off(a)` | 写入 b 的低 1 字节 / 低 2 字节 |
| `addi d, sp, off` | 计算栈对象地址，没有读取内存 |
| `la d, symbol` ★ | 装载符号地址；读取内容还要 load |
| `slli t0, a1, 2; add t0, a0, t0` | a0 为 i32 数组地址、a1 为下标时，计算元素地址 |

项目内存布局：**i32/ptr：4 字节；bool：1 字节；Vec：12 字节，data/len/cap 偏移 0/4/8**。
字访问保证 4 字节对齐，半字保证 2 字节对齐。GEP 计算地址，load 读取内容。

## 分支、调用和返回

| 写法 | 含义 |
| --- | --- |
| `beq a, b, L` / `bne a, b, L` | 相等 / 不等时跳到 L |
| `blt a, b, L` / `bge a, b, L` | 有符号小于 / 大于等于时跳转 |
| `bltu a, b, L` / `bgeu a, b, L` | 无符号小于 / 大于等于时跳转 |
| `beqz a, L` ★ / `bnez a, L` ★ | 等于 0 / 不等于 0 时跳转 |
| `j L` ★ | 无条件跳转，等价于 `jal zero, L` |
| `jal d, L` | 跳转，d 保存本条真实指令的 pc + 4 |
| `jalr d, off(a)` | 跳到 `(a + off) & ~1`，d 保存 pc + 4 |
| `call fn` ★ | 调用函数，覆盖 ra；不自动保存其他值或建立栈帧 |
| `ret` ★ | 返回，等价于 `jalr zero, 0(ra)` |

条件不成立时执行下一条。`a > b` 分支可写 `blt b, a, L`；`a <= b` 可写 `bge b, a, L`。

## 立即数与常见限制

| 项目 | 记住这一点 |
| --- | --- |
| addi、andi/ori/xori、slti/sltiu、内存偏移、jalr 偏移 | **-2048 到 2047**；立即数先符号扩展 |
| 移位 | 立即数量 **0–31**；寄存器量只使用低 5 位 |
| 大常数 / 大栈偏移 | 使用 li；大偏移先用寄存器计算地址 |
| 条件分支 / jal 距离 | 约 **±4 KiB / ±1 MiB**；RV32IM 指令目标需 4 字节对齐 |
| 跨 call 的活跃值 | a/t 寄存器里的旧值需自行保护；用到 s 寄存器需保存并恢复 |
| bool | 内存用 lbu/sb；trunc 到 i1 用 `andi d, a, 1`，不是 snez |
| 负数 | `-7 / 3 = -2`，`-7 % 3 = -1`；算术右移不能直接代替一般有符号除法 |
| REIMU 输出 | `call println_i32`，不使用 ecall；使用命名标签 |

## 常用汇编指示符

| 写法 | 含义 |
| --- | --- |
| `.text` / `.data` / `.section .rodata` / `.bss` | 代码 / 可写数据 / 只读数据 / 未初始化数据 |
| `.globl main` / `name:` | 全局符号 / 地址标签 |
| `.p2align 2` / `.balign 4` | 均表示按 4 字节对齐 |
| `.word` / `.half` / `.byte` | 定义 4 / 2 / 1 字节数据 |
| `.zero n` / `.asciz "text"` | n 个零字节 / 带结尾零的字符串 |

参考：[RV32I](https://docs.riscv.org/reference/isa/v20260120/unpriv/rv32.html)、[M 扩展](https://docs.riscv.org/reference/isa/v20260120/unpriv/m-st-ext.html)、[psABI](https://riscv-non-isa.github.io/riscv-elf-psabi-doc/)、[本地 REIMU 支持](../vendor/REIMU/docs/support.md)。
