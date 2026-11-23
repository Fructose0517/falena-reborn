// Define 32-bit pointers at the given data addresses (restores the references that
// code-range exports use as entry points, after clearListing removed them).
// @category PS2Recomp

import ghidra.app.script.GhidraScript;
import ghidra.program.model.address.Address;
import ghidra.program.model.data.PointerDataType;

public class RestorePointers extends GhidraScript {
    @Override
    public void run() throws Exception {
        int done = 0;
        for (String value : getScriptArgs()) {
            Address address = currentProgram.getAddressFactory().getDefaultAddressSpace().getAddress(Long.decode(value));
            if (currentProgram.getListing().getInstructionAt(address) != null) {
                println("Instruction at " + address + ", skipped");
                continue;
            }
            clearListing(address, address.add(3));
            createData(address, new PointerDataType());
            done++;
        }
        println("Restored " + done + " pointers");
    }
}
