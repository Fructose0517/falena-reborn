// Export disassembled instruction ranges without extending labels through data.
// @category PS2Recomp

import ghidra.app.script.GhidraScript;
import ghidra.program.model.listing.Instruction;
import ghidra.program.model.listing.InstructionIterator;
import ghidra.program.model.mem.MemoryBlock;
import ghidra.program.model.symbol.Reference;
import ghidra.program.model.symbol.ReferenceIterator;
import java.io.File;
import java.io.PrintWriter;

public class ExportInstructionRanges extends GhidraScript {
    @Override
    public void run() throws Exception {
        String[] args = getScriptArgs();
        if (args.length != 1) {
            throw new IllegalArgumentException("Expected one output CSV path");
        }
        long start = -1;
        long end = -1;
        int count = 0;
        try (PrintWriter output = new PrintWriter(new File(args[0]), "UTF-8")) {
            output.println("Name,Start,End,Size");
            InstructionIterator instructions = currentProgram.getListing().getInstructions(true);
            while (instructions.hasNext()) {
                monitor.checkCancelled();
                Instruction instruction = instructions.next();
                MemoryBlock block = currentProgram.getMemory().getBlock(instruction.getAddress());
                if (block == null || !block.isExecute() || !block.isInitialized()) {
                    continue;
                }
                long address = instruction.getAddress().getOffset();
                if (instruction.getLength() != 4 || (address & 3) != 0) {
                    throw new IllegalStateException("Non-R5900 instruction at " + instruction.getAddress());
                }
                boolean functionStart =
                    currentProgram.getFunctionManager().getFunctionAt(instruction.getAddress()) != null;
                boolean addressTaken = false;
                ReferenceIterator references = currentProgram.getReferenceManager()
                    .getReferencesTo(instruction.getAddress());
                while (references.hasNext()) {
                    Reference reference = references.next();
                    if (reference.getReferenceType().isData() || reference.getReferenceType().isCall()) {
                        addressTaken = true;
                        break;
                    }
                }
                if (start >= 0 && (address != end || functionStart || addressTaken)) {
                    writeRange(output, start, end);
                    count++;
                    start = -1;
                }
                if (start < 0) {
                    start = address;
                }
                end = address + instruction.getLength();
            }
            if (start >= 0) {
                writeRange(output, start, end);
                count++;
            }
            if (output.checkError()) {
                throw new java.io.IOException("Could not write instruction map");
            }
        }
        println("Exported " + count + " disassembled ranges. Analysis is not proof of code coverage.");
    }

    private void writeRange(PrintWriter output, long start, long end) {
        output.printf("code_%08X,0x%08X,0x%08X,%d%n", start, start, end, end - start);
    }
}
