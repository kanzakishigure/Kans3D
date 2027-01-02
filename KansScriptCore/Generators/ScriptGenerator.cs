using System;
using System.Collections.Immutable;
using System.Linq;
using System.Text;
using Microsoft.CodeAnalysis;
using Microsoft.CodeAnalysis.CSharp.Syntax;
using Microsoft.CodeAnalysis.Text;

namespace Kans.Generators
{
    [Generator]
    public sealed partial class ScriptGenerator : IIncrementalGenerator
    {
        public void Initialize(IncrementalGeneratorInitializationContext context)
        {
            var exposed = context.SyntaxProvider.ForAttributeWithMetadataName("Kans.ExposeToCinematicsAttribute",
                (_, _) => true, (syntax, _) => syntax.TargetSymbol);
            context.RegisterSourceOutput(exposed, (output, member) =>
            {
                if (member is IFieldSymbol { IsStatic:false, IsConst:false, IsReadOnly:false,
                    DeclaredAccessibility:Accessibility.Public } field && CinematicValue(field.Type) != null &&
                    !field.GetAttributes().Any(a => a.AttributeClass?.ToDisplayString() == "System.NonSerializedAttribute"))
                    for (var t = field.ContainingType.BaseType; t != null; t = t.BaseType)
                        if (t.ToDisplayString() == "Kans.Script") return;
                output.ReportDiagnostic(Diagnostic.Create(new DiagnosticDescriptor("KANS005", "Invalid cinematic field",
                    "{0} must be a public writable serialized instance field on a script of type float, int, bool, Vector2, Vector3, Vector4 or Color",
                    "Scripting", DiagnosticSeverity.Error, true), member.Locations.FirstOrDefault(), member.Name));
            });
            var components = context.AdditionalTextsProvider.Where(f => f.Path.EndsWith("ComponentTypes.def"));
            context.RegisterSourceOutput(components, (output, file) =>
            {
                var text = new StringBuilder("namespace Kans { internal static class ComponentIds {\n");
                foreach (string line in file.GetText()!.ToString().Split('\n'))
                {
                    if (!line.StartsWith("KANS_COMPONENT(")) continue;
                    string[] parts = line.Substring(15).TrimEnd('\r', ')').Split(',');
                    text.Append("internal const uint ").Append(parts[1].Trim()).Append(" = ")
                        .Append(parts[0].Trim()).Append(";\n");
                }
                output.AddSource("ComponentIds.g.cs", SourceText.From(text.Append("} }").ToString(), Encoding.UTF8));
            });
            var classes = context.SyntaxProvider.CreateSyntaxProvider(
                (node, _) => node is ClassDeclarationSyntax c && c.BaseList != null,
                (syntax, _) => syntax.SemanticModel.GetDeclaredSymbol((ClassDeclarationSyntax)syntax.Node) as INamedTypeSymbol)
                .Where(type => type != null && InheritsEntity(type)).Collect();
            var isScriptProject = context.CompilationProvider.Select((compilation, _) =>
            {
                var entity = compilation.GetTypeByMetadataName("Kans.Entity");
                return entity != null && !SymbolEqualityComparer.Default.Equals(entity.ContainingAssembly, compilation.Assembly);
            });
            context.RegisterSourceOutput(classes.Combine(isScriptProject), (output, value) =>
            {
                if (value.Right) EmitRegistry(output, value.Left);
            });
        }

        private static bool InheritsEntity(INamedTypeSymbol? type)
        {
            for (var parent = type?.BaseType; parent != null; parent = parent.BaseType)
                if (parent.ToDisplayString() is "Kans.Entity" or "Kans.Script" or "Kans.GameService") return true;
            return false;
        }

        private static void EmitRegistry(SourceProductionContext output, ImmutableArray<INamedTypeSymbol?> classes)
        {
            bool Service(INamedTypeSymbol? type)
            {
                for (var t = type?.BaseType; t != null; t = t.BaseType)
                    if (t.ToDisplayString() == "Kans.GameService") return true;
                return false;
            }
            bool Supported(INamedTypeSymbol? type)
            {
                if (type == null) return false;
                string? reason = null;
                for (var parent = type.BaseType; parent != null; parent = parent.BaseType)
                    if (parent.ToDisplayString() == "Kans.Entity")
                        reason = "derive from Kans.Script and override Start() and Update() instead of OnCreate() and OnUpdate(float)";
                if (reason == null && (type.IsAbstract || type.IsGenericType)) return false;
                if (reason == null && (type.IsFileLocal ||
                    !type.InstanceConstructors.Any(c => c.Parameters.Length == 0 &&
                        c.DeclaredAccessibility is Accessibility.Public or Accessibility.Internal)))
                    reason = "use a class visible to the registry with a public or internal parameterless constructor";
                if (reason == null) return true;
                output.ReportDiagnostic(Diagnostic.Create(new DiagnosticDescriptor("KANS004", "Invalid script",
                    "Cannot register {0}. {1}", "Scripting", DiagnosticSeverity.Error, true),
                    type.Locations.FirstOrDefault(), type.Name, reason));
                return false;
            }
            classes = classes.Where(Supported).ToImmutableArray();
            var services = classes.Where(Service).Select(t => t!.ToDisplayString()).Distinct().OrderBy(n => n, StringComparer.Ordinal).ToArray();
            var names = classes.Select(c => c!.ToDisplayString()).Distinct().OrderBy(n => n, StringComparer.Ordinal).ToArray();
            var source = new StringBuilder("#nullable enable\nusing global::Kans.Interop;\nusing global::System.Text.Json.Nodes;\nusing global::System.Runtime.CompilerServices;\nnamespace Kans.Generated { public sealed class ScriptRegistry : global::Kans.Interop.IScriptRegistry {\n");
            source.Append("public string[] Names { get; } = new string[] { ");
            foreach (string name in names.Except(services)) source.Append('"').Append(name).Append("\",");
            source.Append("};\npublic string[] ServiceNames { get; } = new string[] { ");
            foreach (string name in services) source.Append('"').Append(name).Append("\",");
            source.Append("};\npublic object? Create(string name) => name switch {\n");
            foreach (string name in names)
                source.Append('"').Append(name).Append("\" => new global::").Append(name).Append("(),\n");
            source.Append("_ => null };\n");
            var types = classes.GroupBy(c => c!.ToDisplayString()).Select(g => g.First()!).ToArray();
            new FieldEmitter(output, source).Emit(types);
            var known = new System.Collections.Generic.HashSet<string> { "Kans.Script" };
            source.Append("public string? NameFor(global::System.Type type) {\n");
            foreach (var type in types)
            {
                var name = type.ToDisplayString();
                source.Append($"if (type == typeof(global::{name})) return \"{name}\";\n");
                bool component = false;
                for (var parent = type.BaseType; parent != null; parent = parent.BaseType)
                    if (parent.ToDisplayString() == "Kans.Script") component = true;
                if (!component) continue;
                foreach (var contract in type.AllInterfaces)
                    known.Add(contract.ToDisplayString());
                for (var parent = type; parent != null && parent.ToDisplayString() != "Kans.Component"; parent = parent.BaseType)
                    known.Add(parent.ToDisplayString());
            }
            source.Append("return null; }\npublic bool Known(global::System.Type type) => ");
            foreach (var name in known.OrderBy(n => n, StringComparer.Ordinal))
                source.Append($"type == typeof(global::{name}) || ");
            source.Append("false;\npublic int Order(object target) {\n");
            foreach (var type in types)
            {
                var attr = type.GetAttributes().FirstOrDefault(a => a.AttributeClass?.ToDisplayString() == "Kans.ExecutionOrderAttribute");
                if (attr != null)
                    source.Append($"if (target.GetType() == typeof(global::{type.ToDisplayString()})) return {attr.ConstructorArguments[0].Value};\n");
            }
            source.Append("return 0; }\n");
            source.Append("public uint CallbackMask(object target) {\n");
            string[] callbacks = { "FixedUpdate", "OnCollisionEnter", "OnCollisionStay", "OnCollisionExit", "OnTriggerEnter", "OnTriggerStay", "OnTriggerExit", "OnControllerColliderHit", "OnJointBreak", "Update", "LateUpdate", "Start", "OnCollisionEnter2D", "OnCollisionStay2D", "OnCollisionExit2D", "OnTriggerEnter2D", "OnTriggerStay2D", "OnTriggerExit2D", "OnJointBreak2D" };
            foreach (var type in types)
            {
                uint mask = 0;
                for (int i = 0; i < callbacks.Length; ++i)
                    for (var parent = type; parent != null && parent.ToDisplayString() != "Kans.Entity" && parent.ToDisplayString() != "Kans.Script"; parent = parent.BaseType)
                        if (parent.GetMembers(callbacks[i]).OfType<IMethodSymbol>().Any(m => m.IsOverride)) { mask |= 1u << i; break; }
                source.Append("if (target.GetType() == typeof(global::").Append(type.ToDisplayString()).Append(")) return ").Append(mask).Append("u;\n");
            }
            source.Append("return 0; }\n");
            source.Append("public bool InvokeTimeline(object target, string method, string payload) {\n");
            int dispatchIndex = 0;
            foreach (var type in types)
            {

                for (var declaring = type; declaring != null && declaring.ToDisplayString() != "Kans.Script" &&
                    declaring.ToDisplayString() != "Kans.Entity"; declaring = declaring.BaseType)
                foreach (var method in declaring.GetMembers().OfType<IMethodSymbol>().Where(m =>
                    m.MethodKind == MethodKind.Ordinary && m.DeclaredAccessibility == Accessibility.Public && !m.IsStatic &&
                    !m.IsGenericMethod && m.ReturnsVoid && m.Parameters.Length == 1 &&
                    m.Parameters[0].Type.SpecialType == SpecialType.System_String && m.Parameters[0].RefKind == RefKind.None))
                {
                    string variable = "e" + dispatchIndex++;
                    source.Append("if (target is global::").Append(type.ToDisplayString()).Append(' ').Append(variable)
                        .Append(" && method == \"").Append(method.Name).Append("\") { ").Append(variable).Append(".@")
                        .Append(method.Name).Append("(payload); return true; }\n");
                }
            }
            source.Append("return false; }\n[global::System.Runtime.CompilerServices.ModuleInitializer] public static void Register() => global::Kans.Interop.ScriptRegistry.Register(new ScriptRegistry());\n} }\n");
            output.AddSource("ScriptRegistry.g.cs", SourceText.From(source.ToString(), Encoding.UTF8));
        }
    }
}
