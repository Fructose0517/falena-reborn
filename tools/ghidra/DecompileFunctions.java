// Decompiles the functions containing the given addresses into one text file (reverse
// engineering aid, e.g. DEVLOG "Cutscene skip: the event interpreter").
// usage: analyzeHeadless <project dir> Suikoden5 -process SLUS_212.91 -noanalysis -readOnly
//        -scriptPath tools/ghidra -postScript DecompileFunctions.java OUT.c 0xADDR [0xADDR ...]
//@category Suikoden5

import ghidra.app.decompiler.DecompInterface;
import ghidra.app.decompiler.DecompileResults;
import ghidra.app.script.GhidraScript;
import ghidra.program.model.address.Address;
import ghidra.program.model.listing.Function;

import java.io.FileWriter;
import java.io.PrintWriter;
import java.util.LinkedHashSet;
import java.util.Set;

public class DecompileFunctions extends GhidraScript
{
    @Override
    protected void run() throws Exception
    {
        String[] args = getScriptArgs();
        if (args.length < 2)
        {
            printerr("usage: DecompileFunctions.java OUT.c 0xADDR ...");
            return;
        }
        DecompInterface decompiler = new DecompInterface();
        decompiler.openProgram(currentProgram);
        Set<Function> functions = new LinkedHashSet<>();
        for (int i = 1; i < args.length; ++i)
        {
            Address address = toAddr(Long.decode(args[i]));
            Function function = getFunctionContaining(address);
            if (function == null)
                println("no function at " + args[i]);
            else
                functions.add(function);
        }
        try (PrintWriter out = new PrintWriter(new FileWriter(args[0])))
        {
            for (Function function : functions)
            {
                DecompileResults result = decompiler.decompileFunction(function, 120, monitor);
                out.println("// ==== " + function.getName() + " @ " + function.getEntryPoint());
                out.println(result.decompileCompleted() ? result.getDecompiledFunction().getC() : "// decompilation failed: " + result.getErrorMessage());
            }
        }
        decompiler.dispose();
        println("decompiled " + functions.size() + " function(s) into " + args[0]);
    }
}
