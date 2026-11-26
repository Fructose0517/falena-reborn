// Remove functions (and their disassembly) wrongly created at the given addresses,
// e.g. data words recovered as code by an over-broad seed list.
// @category PS2Recomp

import ghidra.app.script.GhidraScript;
import ghidra.program.model.address.Address;
import ghidra.program.model.listing.Function;

public class RemoveRecoveredFunctions extends GhidraScript {
    @Override
    public void run() throws Exception {
        for (String value : getScriptArgs()) {
            Address address = currentProgram.getAddressFactory().getDefaultAddressSpace().getAddress(Long.decode(value));
            Function function = currentProgram.getFunctionManager().getFunctionAt(address);
            if (function == null) {
                println("No function at " + address);
                continue;
            }
            Address end = function.getBody().getMaxAddress();
            currentProgram.getFunctionManager().removeFunction(address);
            clearListing(address, end);
            println("Removed function at " + address + " (to " + end + ")");
        }
    }
}
