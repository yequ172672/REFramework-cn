using System.Reflection;
using System.Runtime.InteropServices;
using Microsoft.CodeAnalysis;
using Microsoft.CodeAnalysis.CSharp;
using REFrameworkNET;

// A generated proxy enum directly references the running CoreLib, like game wrappers.
var runtime = RuntimeEnvironment.GetRuntimeDirectory();
var runtimeRefs = new List<MetadataReference>();
foreach (var path in Directory.GetFiles(runtime, "*.dll")) {
    try { AssemblyName.GetAssemblyName(path); runtimeRefs.Add(MetadataReference.CreateFromFile(path)); }
    catch (BadImageFormatException) { }
}
var proxyPath = Path.Combine(Path.GetTempPath(), "REFCompilerProxy-" + Guid.NewGuid() + ".dll");
var proxy = CSharpCompilation.Create("GameProxy", new[] {
    CSharpSyntaxTree.ParseText("namespace GameProxy { public enum Part { Body, Weapon } }")
}, runtimeRefs, new CSharpCompilationOptions(OutputKind.DynamicallyLinkedLibrary));
using (var output = File.Create(proxyPath)) {
    var emit = proxy.Emit(output);
    if (!emit.Success) throw new Exception(string.Join("\n", emit.Diagnostics));
}
try {
    // LoadFile supplies Location, which production metadata discovery uses.
    var assembly = Assembly.LoadFile(proxyPath);
    var refs = Compiler.GenerateExhaustiveMetadataReferences(null, new List<Assembly> { assembly });
    var source = CSharpSyntaxTree.ParseText("public class Mod { public GameProxy.Part Value = GameProxy.Part.Body; }");
    var compiled = CSharpCompilation.Create("Mod", new[] { source }, refs,
        new CSharpCompilationOptions(OutputKind.DynamicallyLinkedLibrary));
    using var bytes = new MemoryStream();
    var result = compiled.Emit(bytes);
    if (!result.Success) throw new Exception(string.Join("\n", result.Diagnostics));
    if (!refs.Any(r => r.FilePath == typeof(object).Assembly.Location))
        throw new Exception("Running CoreLib missing from compiler metadata");
    Console.WriteLine("PASS: runtime-generated enum plugin compiles with the SDK installed.");
} finally {
    // A loaded assembly may remain locked until exit on Windows.
    try { File.Delete(proxyPath); }
    catch (IOException) { Console.WriteLine("Temporary proxy remains locked until process exit: " + proxyPath); }
    catch (UnauthorizedAccessException) { Console.WriteLine("Temporary proxy remains locked until process exit: " + proxyPath); }
}
