// Recover aligned instruction targets confirmed by execution or a guest callback table.
// @category PS2Recomp

import ghidra.app.script.GhidraScript;
import ghidra.program.model.address.Address;
import ghidra.program.model.listing.Function;
import ghidra.program.model.mem.MemoryBlock;

public class RecoverIndirectTargets extends GhidraScript {
    @Override
    public void run() throws Exception {
        String[] args = getScriptArgs();
        if (args.length == 0) {
            throw new IllegalArgumentException("Expected evidenced indirect target addresses");
        }
        for (String value : args) {
            long offset = Long.decode(value);
            Address address = currentProgram.getAddressFactory()
                .getDefaultAddressSpace().getAddress(offset);
            MemoryBlock block = currentProgram.getMemory().getBlock(address);
            if ((offset & 3L) != 0 || block == null || !block.isInitialized() || !block.isExecute()) {
                throw new IllegalArgumentException(
                    String.format("Target 0x%08X is not aligned initialized executable memory", offset));
            }
            if (currentProgram.getFunctionManager().getFunctionAt(address) != null) {
                println("Already a function: " + address);
                continue;
            }
            clearListing(address, address.add(3));
            disassemble(address);
            Function function = createFunction(address, null);
            if (function == null || currentProgram.getListing().getInstructionAt(address) == null) {
                throw new IllegalStateException("Could not recover runtime target " + address);
            }
            println("Recovered " + function.getName() + " at " + function.getEntryPoint()
                + ", body size=" + function.getBody().getNumAddresses());
        }
    }
}
