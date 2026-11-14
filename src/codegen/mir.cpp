#include "codegen/mir.h"
#include "codegen/abi.h"
#include <ostream>

namespace rx::codegen {

VReg createVReg(MFunction &function, CgTypeId type, const CgTypeArena &arena,
                const std::string &name) {
  auto tmp = classifyABIType(type, arena);
  if (tmp != ABITypeKind::Scalar) {
    return InvalidVReg;
  }
  VReg id = (int)function.vregs.size();
  function.vregs.push_back(VRegInfo{type, name});
  return id;
}
FrameIndex addStackObject(MFunction &function, std::uint32_t size,
                          std::uint32_t align, StackObjectKind kind,
                          const std::string &name) {
  FrameIndex idx = (int)function.stackObjects.size();
  if (align == 0 || (align & (align - 1)) != 0) {
    return InvalidFrameIndex;
  }
  function.stackObjects.push_back(StackObject{size, align, kind, name});
  return idx;
}
std::vector<VReg> getDefs(const MInstruction &instruction) {
  if (instruction.result == InvalidVReg) {
    return std::vector<VReg>();
  }
  return std::vector<VReg>{instruction.result};
}
std::vector<VReg> getUses(const MInstruction &instruction) {
  std::vector<VReg> res;
  for (const MOperand &operand : instruction.operands) {
    if (operand.kind == MOperandKind::VReg && operand.index != 0) {
      bool flag = 0;
      for (auto idx : res) {
        flag |= (idx == operand.index);
      }
      if (!flag) {
        res.push_back(operand.index);
      }
    }
  }
  if (instruction.opcode == MOpcode::Call) {
    for (const MOperand &operand : instruction.call.arguments) {
      if (operand.kind == MOperandKind::VReg && operand.index != 0) {
        bool flag = 0;
        for (auto idx : res) {
          flag |= (idx == operand.index);
        }
        if (!flag) {
          res.push_back(operand.index);
        }
      }
    }
  }
  return res;
}
bool isTerminator(MOpcode opcode) {
  return (opcode == MOpcode::Jump || opcode == MOpcode::Branch ||
          opcode == MOpcode::Return || opcode == MOpcode::Unreachable);
}
bool mayReadMemory(const MInstruction &instruction) {
  auto op = instruction.opcode;
  return (op == MOpcode::Load8 || op == MOpcode::Load32 ||
          op == MOpcode::AggregateCopy || op == MOpcode::Call);
}
bool mayWriteMemory(const MInstruction &instruction) {
  auto op = instruction.opcode;
  return (op == MOpcode::Store8 || op == MOpcode::Store32 ||
          op == MOpcode::AggregateCopy || op == MOpcode::Call);
}
bool hasSideEffects(const MInstruction &instruction) {
  if (isTerminator(instruction.opcode)) {
    return true;
  } else if (mayReadMemory(instruction) || mayWriteMemory(instruction)) {
    return true;
  }
  return false;
}
const std::vector<PhysReg> &getClobbers(const MInstruction &instruction) {
  static const std::vector<PhysReg> empty;
  if (instruction.opcode == MOpcode::Call) {
    return callerSavedRegisters();
  } else if (instruction.opcode == MOpcode::AggregateCopy) {
    return callerSavedRegisters();
  }
  return empty;
}
const char *opcodeName(MOpcode opcode) {
  switch (opcode) {
  case MOpcode::Invalid:
    return "Invalid";
  case MOpcode::LoadImm:
    return "LoadImm";
  case MOpcode::Copy:
    return "Copy";
  case MOpcode::FrameAddr:
    return "FrameAddr";
  case MOpcode::Load8:
    return "Load8";
  case MOpcode::Load32:
    return "Load32";
  case MOpcode::Store8:
    return "Store8";
  case MOpcode::Store32:
    return "Store32";
  case MOpcode::Add:
    return "Add";
  case MOpcode::Sub:
    return "Sub";
  case MOpcode::Mul:
    return "Mul";
  case MOpcode::Div:
    return "Div";
  case MOpcode::Divu:
    return "Divu";
  case MOpcode::Rem:
    return "Rem";
  case MOpcode::Remu:
    return "Remu";
  case MOpcode::And:
    return "And";
  case MOpcode::Or:
    return "Or";
  case MOpcode::Xor:
    return "Xor";
  case MOpcode::Sll:
    return "Sll";
  case MOpcode::Srl:
    return "Srl";
  case MOpcode::Sra:
    return "Sra";
  case MOpcode::Slt:
    return "Slt";
  case MOpcode::Sltu:
    return "Sltu";
  case MOpcode::AggregateCopy:
    return "AggregateCopy";
  case MOpcode::Call:
    return "Call";
  case MOpcode::Jump:
    return "Jump";
  case MOpcode::Branch:
    return "Branch";
  case MOpcode::Return:
    return "Return";
  case MOpcode::Unreachable:
    return "Unreachable";
  }
  return "Invalid";
}
void printOperand(std::ostream &out, const MOperand &operand) {
  switch (operand.kind) {
  case MOperandKind::VReg:
    out << "v" << operand.index;
    return;
  case MOperandKind::Immediate:
    out << std::to_string(operand.bits);
    return;
  case MOperandKind::FrameIndex:
    out << "fi" << operand.index;
    return;
  case MOperandKind::Block:
    out << "bb" << operand.index;
    return;
  }
  out << "<invalid-operand>";
}
void printFunction(std::ostream &out, const MFunction &function) {
  auto printLocation = [&](const ArgLocation &location) {
    switch (location.kind) {
    case ArgLocationKind::Register:
      out << registerName(location.reg);
      break;
    case ArgLocationKind::Stack:
      out << "call_sp+" << location.stackOffset;
      break;
    default:
      out << "<invalid-location>";
      break;
    }
  };
  auto printReturn = [&](const FunctionABI &abi) {
    out << "return=";
    switch (abi.returnKind) {
    case ReturnKind::Void:
      out << "Void";
      break;
    case ReturnKind::Scalar:
      out << "Scalar";
      break;
    case ReturnKind::Indirect:
      out << "Indirect";
      break;
    default:
      out << "Invalid";
      break;
    }
    out << " type#" << abi.returnType;
  };
  auto printVRegs = [&](const std::vector<VReg> &values) {
    out << "{";
    for (std::size_t i = 0; i < values.size(); ++i) {
      if (i != 0) {
        out << ",";
      }
      out << "v" << values[i];
    }
    out << "}";
  };

  out << "function " << function.name << " ";
  printReturn(function.abi);
  out << " stackArgBytes=" << function.abi.stackArgBytes << "\n";
  if (function.abi.returnKind == ReturnKind::Indirect) {
    out << "  hiddenReturn ";
    printLocation(function.abi.hiddenReturn);
    out << " -> v" << function.hiddenReturn << "\n";
  }
  for (std::size_t i = 0; i < function.abi.arguments.size() ||
                          i < function.parameters.size(); ++i) {
    out << "  param#" << i;
    if (i < function.abi.arguments.size()) {
      const ABIArgument &argument = function.abi.arguments[i];
      out << " type#" << argument.type
          << " indirect=" << (argument.indirect ? 1 : 0) << " ";
      printLocation(argument.location);
    } else {
      out << " <missing ABI>";
    }
    if (i < function.parameters.size()) {
      const MParameter &parameter = function.parameters[i];
      out << " -> v" << parameter.incoming << " name=" << parameter.name;
      if (parameter.localObject != InvalidFrameIndex) {
        out << " localObject=fi" << parameter.localObject;
      }
    } else {
      out << " <missing binding>";
    }
    out << "\n";
  }
  for (std::size_t i = 0; i < function.stackObjects.size(); ++i) {
    const StackObject &object = function.stackObjects[i];
    out << "  fi" << i << " size=" << object.size << " align=" << object.align
        << " kind=";
    switch (object.kind) {
    case StackObjectKind::Alloca:
      out << "Alloca";
      break;
    case StackObjectKind::Spill:
      out << "Spill";
      break;
    case StackObjectKind::Aggregate:
      out << "Aggregate";
      break;
    default:
      out << "Invalid";
      break;
    }
    out << " name=" << object.name << "\n";
  }
  for (std::size_t i = 1; i < function.vregs.size(); ++i) {
    const VRegInfo &value = function.vregs[i];
    out << "  v" << i << " type#" << value.type << " name=" << value.name
        << "\n";
  }
  for (std::size_t i = 0; i < function.blocks.size(); ++i) {
    const MBasicBlock &block = function.blocks[i];
    out << "bb" << i << "(" << block.label << "):\n";
    for (const MInstruction &instruction : block.instructions) {
      out << "  ";
      if (instruction.result != InvalidVReg) {
        out << "v" << instruction.result << " = ";
      }
      out << opcodeName(instruction.opcode);
      for (std::size_t j = 0; j < instruction.operands.size(); ++j) {
        out << (j == 0 ? " " : ", ");
        printOperand(out, instruction.operands[j]);
      }
      if (instruction.opcode == MOpcode::Call) {
        const CallInfo &call = instruction.call;
        out << " " << call.callee << "(";
        for (std::size_t j = 0; j < call.arguments.size() ||
                                j < call.abi.arguments.size(); ++j) {
          if (j != 0) {
            out << ", ";
          }
          if (j < call.arguments.size()) {
            printOperand(out, call.arguments[j]);
          } else {
            out << "<missing argument>";
          }
          out << " -> ";
          if (j < call.abi.arguments.size()) {
            const ABIArgument &argument = call.abi.arguments[j];
            printLocation(argument.location);
            out << " type#" << argument.type
                << " indirect=" << (argument.indirect ? 1 : 0);
          } else {
            out << "<missing ABI>";
          }
        }
        out << ") ";
        printReturn(call.abi);
        if (call.abi.returnKind == ReturnKind::Indirect) {
          out << " hiddenReturn=";
          printLocation(call.abi.hiddenReturn);
        }
        out << " resultObject=";
        if (call.resultObject == InvalidFrameIndex) {
          out << "none";
        } else {
          out << "fi" << call.resultObject;
        }
        out << " stackArgBytes=" << call.abi.stackArgBytes;
      }
      out << " ; defs=";
      printVRegs(getDefs(instruction));
      out << " uses=";
      printVRegs(getUses(instruction));
      out << " read=" << (mayReadMemory(instruction) ? 1 : 0)
          << " write=" << (mayWriteMemory(instruction) ? 1 : 0)
          << " sideEffect=" << (hasSideEffects(instruction) ? 1 : 0)
          << " terminator=" << (isTerminator(instruction.opcode) ? 1 : 0)
          << " clobbers={";
      const std::vector<PhysReg> &clobbers = getClobbers(instruction);
      for (std::size_t j = 0; j < clobbers.size(); ++j) {
        if (j != 0) {
          out << ",";
        }
        out << registerName(clobbers[j]);
      }
      out << "}\n";
    }
  }
}

} // namespace rx::codegen
