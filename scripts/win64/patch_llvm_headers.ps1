<#
.SYNOPSIS
    Makes the installed LLVM headers compile with MSVC 14.52 and newer.

.DESCRIPTION
    clang/Basic/Diagnostic.h defines DiagnosticsEngine::takeClient() inline,
    returning a unique_ptr<DiagnosticConsumer> before DiagnosticConsumer is
    defined. MSVC 14.52 rejects that. The body is moved after the definition.

    Running it again does nothing. It fails when the header no longer has the
    inline form, which means this script can be removed.

.PARAMETER LlvmRoot
    The unpacked LLVM release, the directory that holds include/ and lib/.
#>
param(
    [Parameter(Mandatory)]
    [string]$LlvmRoot
)

$ErrorActionPreference = "Stop"

$header = Join-Path $LlvmRoot "include\clang\Basic\Diagnostic.h"
$text = [System.IO.File]::ReadAllText($header)
$inline = '  std::unique_ptr<DiagnosticConsumer> takeClient() { return std::move(Owner); }'
$declaration = '  std::unique_ptr<DiagnosticConsumer> takeClient();'
$closing = '} // namespace clang'
$definition = "inline std::unique_ptr<DiagnosticConsumer> DiagnosticsEngine::takeClient() {`n  return std::move(Owner);`n}`n`n"

if ($text.Contains('DiagnosticsEngine::takeClient()')) {
    Write-Host "Diagnostic.h already patched"
    return
}
if (-not $text.Contains($inline) -or $text.IndexOf($closing) -lt 0) {
    throw "Diagnostic.h no longer has the inline takeClient(); remove patch_llvm_headers.ps1 and its callers"
}

$text = $text.Replace($inline, $declaration)
$last = $text.LastIndexOf($closing)
$text = $text.Insert($last, $definition)
[System.IO.File]::WriteAllText($header, $text, (New-Object System.Text.UTF8Encoding($false)))

if (-not (Select-String -Path $header -SimpleMatch 'DiagnosticsEngine::takeClient()' -Quiet)) {
    throw "Diagnostic.h patch verification failed"
}
Write-Host "Diagnostic.h patched"
