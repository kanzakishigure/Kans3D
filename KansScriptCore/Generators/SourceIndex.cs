using System.Text;
using Microsoft.CodeAnalysis;
using Microsoft.CodeAnalysis.CSharp.Syntax;
using Microsoft.CodeAnalysis.Text;

namespace Kans.Generators
{
    [Generator]
    public sealed class SourceIndex : IIncrementalGenerator
    {
        public void Initialize(IncrementalGeneratorInitializationContext context)
        {
            var declarations = context.SyntaxProvider.CreateSyntaxProvider(
                (node, _) => node is ClassDeclarationSyntax,
                (syntax, cancellation) =>
                {
                    var node = (ClassDeclarationSyntax)syntax.Node;
                    var symbol = syntax.SemanticModel.GetDeclaredSymbol(node, cancellation);
                    var span = node.Identifier.GetLocation().GetLineSpan();
                    return $"//{symbol?.ToDisplayString()}\t{span.StartLinePosition.Line + 1}\t{(node.BaseList == null ? 0 : 1)}\t{span.Path}";
                });
            context.RegisterSourceOutput(declarations.Collect(), (output, rows) =>
                output.AddSource("Classes.g.cs", SourceText.From(string.Join("\n", rows), Encoding.UTF8)));
        }
    }
}
