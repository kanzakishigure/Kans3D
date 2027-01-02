using Microsoft.CodeAnalysis;
using Microsoft.CodeAnalysis.CSharp;
using System.Linq;
using System.Text;
using System.Collections.Generic;

namespace Kans.Generators
{
    public sealed partial class ScriptGenerator
    {
        private static string? CinematicValue(ITypeSymbol type) => type.ToDisplayString() switch
        {
            "float" => "v.X", "int" => "(int)v.X", "bool" => "v.X != 0",
            "Kans.Vector2" => "new global::Kans.Vector2(v.X,v.Y)",
            "Kans.Vector3" => "new global::Kans.Vector3(v.X,v.Y,v.Z)",
            "Kans.Vector4" => "v", "Kans.Color" => "new global::Kans.Color(v.X,v.Y,v.Z,v.W)",
            _ => null
        };
        private sealed class FieldEmitter(SourceProductionContext output, StringBuilder source)
        {
#pragma warning disable RS2008
            private static DiagnosticDescriptor Unsupported(DiagnosticSeverity severity) => new("KANS003", "Unsupported script field",
                "Cannot serialize {0} of type {1}. Use a supported field type or mark the field [NonSerialized].", "Serialization", severity, true);
            private static readonly DiagnosticDescriptor ExplicitField = Unsupported(DiagnosticSeverity.Error);
            private static readonly DiagnosticDescriptor PublicField = Unsupported(DiagnosticSeverity.Warning);
            private static readonly DiagnosticDescriptor HiddenField = new("KANS006", "Hidden cinematic field",
                "{0} hides a cinematic field or an inherited field of the same name. Use a distinct name.",
                "Scripting", DiagnosticSeverity.Error, true);
#pragma warning restore RS2008
            private int index;
            private INamedTypeSymbol[] registered = [];
            private readonly StringBuilder metadata = new();

            // JSON in generated comments is available to the editor without loading the assembly.
            private static string JsonString(string text) =>
                "\"" + string.Concat(text.Select(c => "\\u" + ((int)c).ToString("x4"))) + "\"";

            private void Describe(INamedTypeSymbol owner, ISymbol member, ITypeSymbol value)
            {
                var tooltip = Attr(member,"Tooltip").FirstOrDefault()?.ConstructorArguments[0].Value as string ?? "";
                var range = Attr(member,"Range").FirstOrDefault();
                var choices = value.TypeKind == TypeKind.Enum
                    ? string.Join(",", value.GetMembers().OfType<IFieldSymbol>().Where(f => f.HasConstantValue)
                        .Select(f => JsonString(f.Name))) : "";
                metadata.Append("//{\"class\":").Append(JsonString(owner.ToDisplayString()))
                    .Append(",\"name\":").Append(JsonString(member.Name))
                    .Append(",\"type\":").Append(JsonString(value.ToDisplayString()))
                    .Append(",\"tooltip\":").Append(JsonString(tooltip))
                    .Append(",\"choices\":[").Append(choices).Append(']');
                if (Attr(member,"ExposeToCinematics").Any())
                {
                    var aliases = Attr(member,"FormerlySerializedAs").Select(a => JsonString((string)a.ConstructorArguments[0].Value!));
                    int width = value.ToDisplayString() switch { "Kans.Vector2" => 2, "Kans.Vector3" => 3,
                        "Kans.Vector4" or "Kans.Color" => 4, _ => 1 };
                    metadata.Append(",\"cinematic\":true,\"width\":").Append(width)
                        .Append(",\"aliases\":[").Append(string.Join(",",aliases)).Append(']');
                }
                if (range != null && range.ConstructorArguments.Length >= 2)
                {
                    string Number(int i) => System.Convert.ToString(range.ConstructorArguments[i].Value,
                        System.Globalization.CultureInfo.InvariantCulture) ?? "null";
                    metadata.Append(",\"min\":").Append(Number(0)).Append(",\"max\":").Append(Number(1));
                }
                metadata.Append("}\n");
            }
            private static string Quote(string s) => Microsoft.CodeAnalysis.CSharp.SymbolDisplay.FormatLiteral(s, true);
            private static string Full(ITypeSymbol t) => t.ToDisplayString(SymbolDisplayFormat.FullyQualifiedFormat);
            private static IEnumerable<AttributeData> Attr(ISymbol s, string name) =>
                s.GetAttributes().Where(a => a.AttributeClass?.Name == name + "Attribute");
            private static string Arg(ISymbol s, string name, int i = 0, string fallback = "\"\"") =>
                Attr(s,name).FirstOrDefault()?.ConstructorArguments[i].ToCSharpString() ?? fallback;

            private readonly StringBuilder trace = new();

            public void Emit(INamedTypeSymbol[] types)
            {
                registered = types;
                source.Append("#nullable disable\n");
                var table = new StringBuilder("public ScriptField[] Fields(string name) => name switch {\n");
                foreach (var type in types)
                {
                    trace.Append("case ").Append(Quote(type.ToDisplayString())).Append(": {\n");
                    table.Append(Quote(type.ToDisplayString())).Append(" => ").Append(Members(type,0)).Append(",\n");
                    trace.Append("break; }\n");
                }
                source.Append("public void TraceAssets(string name, object o, global::System.Action<global::Kans.AssetHandle> visit) { switch(name) {\n")
                    .Append(trace).Append("} }\n");
                output.AddSource("ScriptFields.g.cs", Microsoft.CodeAnalysis.Text.SourceText.From(metadata.ToString(), Encoding.UTF8));
                source.Append(table).Append("_ => new ScriptField[0] };\n#nullable enable\n");
            }

            private (string Get, string Set) Access(INamedTypeSymbol owner, ISymbol member)
            {
                string id = "Access" + index++, ot = Full(owner);
                string receiver = owner.IsValueType ? "ref Unsafe.Unbox<" + ot + ">(o)" : "(" + ot + ")o";
                // UnsafeAccessor must match the declaring type's generic parameters, even
                // though the registry and field codec use the closed script type.
                string prefix = "";
                int wrappers = 0;
                var owners = new Stack<INamedTypeSymbol>();
                for (var t = owner; t != null; t = t.ContainingType)
                    if (t.Arity > 0) owners.Push(t);
                foreach (var generic in owners)
                {
                    string wrapper = id + "Owner" + wrappers++;
                    var definition = generic.OriginalDefinition;
                    var parameters = definition.ToDisplayParts(GenericDeclaration)
                        .SkipWhile(p => !SymbolEqualityComparer.Default.Equals(p.Symbol, definition)).Skip(1);
                    source.Append($"internal static class {wrapper}{string.Concat(parameters)} {{\n");
                    prefix += wrapper + "<" + string.Join(",", generic.TypeArguments.Select(Full)) + ">.";
                }
                string vt = Full(member is IFieldSymbol f ? f.OriginalDefinition.Type :
                    ((IPropertySymbol)member).OriginalDefinition.Type);
                string parameter = (owner.IsValueType ? "ref " : "") + Full(owner.OriginalDefinition) + " item";
                string get = prefix + id + "(" + receiver + ")", set = get + "=v";
                if (member is IFieldSymbol)
                    source.Append($"[UnsafeAccessor(UnsafeAccessorKind.Field, Name={Quote(member.Name)})] internal static extern ref {vt} {id}({parameter});\n");
                else
                {
                    source.Append($"[UnsafeAccessor(UnsafeAccessorKind.Method, Name=\"get_{member.Name}\")] internal static extern {vt} {id}({parameter});\n");
                    source.Append($"[UnsafeAccessor(UnsafeAccessorKind.Method, Name=\"set_{member.Name}\")] internal static extern void Set{id}({parameter},{vt} value);\n");
                    set = $"{prefix}Set{id}({receiver},v)";
                }
                source.Append('}', wrappers);
                return (get, set);
            }

            // Lifetime follows storage, including private, readonly and auto-property fields.
            // The visitor never calls a script property or changes its persistence policy.
            private void TraceField(INamedTypeSymbol owner, IFieldSymbol field)
            {
                ITypeSymbol element = field.Type;
                if (element is IArrayTypeSymbol array) element = array.ElementType;
                else if (element is INamedTypeSymbol list && list.OriginalDefinition.ToDisplayString() == "System.Collections.Generic.List<T>")
                    element = list.TypeArguments[0];
                if (element is not INamedTypeSymbol value || !value.IsValueType) return;
                bool handle = value.ToDisplayString() == "Kans.AssetHandle";
                if (!handle && !value.AllInterfaces.Any(i => i.ToDisplayString() == "Kans.IAssetReference")) return;
                string read = Access(owner, field).Get;
                string suffix = handle ? "" : ".Handle";
                if (SymbolEqualityComparer.Default.Equals(element, field.Type))
                    trace.Append($"visit({read}{suffix});\n");
                else
                    trace.Append($"{{ if ({read} is {{}} values) foreach (var item in values) visit(item{suffix}); }}\n");
            }

            private string Members(INamedTypeSymbol type, int depth)
            {
                var hierarchy = new Stack<INamedTypeSymbol>();
                for (var t = type; t != null && t.ToDisplayString() is not ("Kans.GameService" or "Kans.Script" or "Kans.Entity" or "object" or "System.ValueType"); t = t.BaseType)
                    hierarchy.Push(t);
                var list = new StringBuilder("new ScriptField[]{");
                foreach (var owner in hierarchy)
                foreach (var member in owner.GetMembers())
                {
                    if (depth == 0 && member is IFieldSymbol { IsStatic:false, IsConst:false } storage)
                        TraceField(owner, storage);
                    bool exposed = depth == 0 && Attr(member,"ExposeToCinematics").Any();
                    if (member.IsStatic || member.IsImplicitlyDeclared || Attr(member,"NonSerialized").Any()) continue;
                    if (depth == 0 && member is IFieldSymbol or IPropertySymbol)
                        for (var parent = owner.BaseType; parent != null; parent = parent.BaseType)
                            if (parent.GetMembers(member.Name).Any(other => other is IFieldSymbol or IPropertySymbol &&
                                (Attr(other,"ExposeToCinematics").Any() || (exposed && other.DeclaredAccessibility == Accessibility.Public))))
                            {
                                output.ReportDiagnostic(Diagnostic.Create(HiddenField, member.Locations.FirstOrDefault(), member.Name));
                                break;
                            }
                    bool marked = Attr(member,"Serialize").Any();
                    ITypeSymbol value;
                    if (member is IFieldSymbol field && !field.IsReadOnly && !field.IsConst &&
                        (marked || member.DeclaredAccessibility == Accessibility.Public)) value = field.Type;
                    else if (marked && member is IPropertySymbol { IsIndexer:false, GetMethod:not null, SetMethod:{ IsInitOnly:false } } prop)
                        value = prop.Type;
                    else continue;
                    var codec = Codec(value,depth);
                    if (codec == null)
                    {
                        if (marked || value.TypeKind != TypeKind.Delegate)
                            output.ReportDiagnostic(Diagnostic.Create(marked ? ExplicitField : PublicField,
                                member.Locations.FirstOrDefault(), member.Name, value));
                        continue;
                    }
                    if (depth == 0) Describe(type, member, value);
                    var (get, set) = Access(owner, member);
                    string aliases = string.Join(",",Attr(member,"FormerlySerializedAs").Select(a => a.ConstructorArguments[0].ToCSharpString()));
                    string hidden = Attr(member,"HideInInspector").Any() ? "true" : "false";
                    string cinematic = "";
                    if (exposed && CinematicValue(value) is string expression)
                        cinematic = $",{Quote(value.ToDisplayString())},v=>{expression}";
                    list.Append($"ScriptField.Make({Quote(member.Name)},new string[]{{{aliases}}},{hidden},{Arg(member,"Header")},{Arg(member,"Tooltip")}," +
                        $"{Arg(member,"Range",0,"null")},{Arg(member,"Range",1,"null")},{codec},o=>{get},(o,v)=>{set}{cinematic}),\n");
                }
                return list.Append("}").ToString();
            }

            private static readonly SymbolDisplayFormat GenericDeclaration = SymbolDisplayFormat.FullyQualifiedFormat
                .WithGenericsOptions(SymbolDisplayGenericsOptions.IncludeTypeParameters | SymbolDisplayGenericsOptions.IncludeTypeConstraints);

            // The script classes a reference of this type can hold, for the lists of the editor.
            private string Classes(INamedTypeSymbol wanted)
            {
                bool script = false;
                for (var b = wanted.BaseType; b != null; b = b.BaseType) script |= b.ToDisplayString() == "Kans.Script";
                if (!script) return "";
                return string.Concat(registered.Where(c => {
                    for (INamedTypeSymbol? b = c; b != null; b = b.BaseType)
                        if (b.ToDisplayString() == wanted.ToDisplayString().TrimEnd('?')) return true;
                    return false;
                }).Select(c => "," + Quote(c.ToDisplayString())));
            }

            private string? Codec(ITypeSymbol t, int depth)
            {
                if (depth > 8 || t.DeclaredAccessibility == Accessibility.Private) return null;
                string vt = Full(t), type = t.ToDisplayString().TrimEnd('?');
                string prefix = $"new FieldCodec<{vt}>({Quote(type)},";
                if (type is "bool" or "int" or "uint" or "long" or "ulong" or "float" or "double" or "string")
                    return prefix + $"v=>JsonValue.Create(v),n=>n.GetValue<{vt}>())";
                if (t is IArrayTypeSymbol a && a.Rank == 1 && Codec(a.ElementType,depth+1) is string element)
                    return $"ScriptField.ArrayOf({element})";
                if (!(t is INamedTypeSymbol named)) return null;
                if (named.OriginalDefinition.ToDisplayString() == "System.Collections.Generic.List<T>" &&
                    Codec(named.TypeArguments[0],depth+1) is string item) return $"ScriptField.ListOf({item})";
                if (named.IsGenericType || named.IsRefLikeType) return null;
                if (t.TypeKind == TypeKind.Enum)
                {
                    string names = string.Join(",",named.GetMembers().OfType<IFieldSymbol>().Where(f=>f.HasConstantValue).Select(f=>Quote(f.Name)));
                    string values = string.Join(",",named.GetMembers().OfType<IFieldSymbol>().Where(f=>f.HasConstantValue)
                        .Select(f => $"unchecked((ulong){vt}.@{f.Name})"));
                    return $"ScriptField.Enumeration<{vt}>(\"enum:{type}\",{(Attr(t,"Flags").Any() ? "true":"false")},new string[]{{{names}}},new ulong[]{{{values}}},e=>unchecked((ulong)e),b=>unchecked(({vt})b))";
                }
                string axes = type switch { "Kans.Vector2"=>"XY","Kans.Vector3"=>"XYZ","Kans.Vector4" or "Kans.Quaternion"=>"XYZW","Kans.Color"=>"RGBA",_=>"" };
                if (axes.Length != 0)
                    return prefix + "v=>new JsonArray(" + string.Join(",",axes.Select(x=>"v."+x)) + "),n=>new " + vt + "(" +
                        string.Join(",",axes.Select((x,i)=>$"n[{i}].GetValue<float>()")) + "))";
                if (type == "Kans.AssetHandle" || named.AllInterfaces.Any(i=>i.ToDisplayString()=="Kans.IAssetReference"))
                {
                    string read = "global::Kans.AssetHandle.Parse(n[\"$asset\"].GetValue<string>())";
                    return prefix + "v=>new JsonObject{[\"$asset\"]=v" + (type=="Kans.AssetHandle"?"":".Handle") +
                        ".PersistentId()},n=>" + (type=="Kans.AssetHandle"?read:$"new {vt}({read})") + ")";
                }
                for (var b = named; b != null; b = b.BaseType)
                    if (b.ToDisplayString().TrimEnd('?') is "Kans.Entity" or "Kans.Component") return $"ScriptField.Reference<{vt}>(\"ref:{type}\"{Classes(named)})";
                if (Attr(t,"Serializable").Any() && !named.IsAbstract && named.InstanceConstructors.Any(c=>c.Parameters.Length==0 && c.DeclaredAccessibility==Accessibility.Public))
                    return $"ScriptField.Record<{vt}>({Quote(type)},{Members(named,depth+1)})";
                return null;
            }
        }
    }
}
