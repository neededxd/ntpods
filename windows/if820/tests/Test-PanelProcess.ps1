# Verify the real process transport against a local fake host, without USB access.
[CmdletBinding()]
param()
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version 2.0
& (Join-Path $PSScriptRoot '..\scripts\Open-Controls.ps1') -SelfTest

$testDir = Join-Path ([IO.Path]::GetTempPath()) ('ntpods-panel-' + [Guid]::NewGuid().ToString('N'))
[void](New-Item -ItemType Directory -Path $testDir)
$fakeExe = Join-Path $testDir 'FakeNTPodsHost.exe'
$transport = $null
try {
    Add-Type -OutputAssembly $fakeExe -OutputType ConsoleApplication -TypeDefinition @'
using System;
using System.Text;
public static class FakeNTPodsHost {
    public static void Main(string[] args) {
        Console.OutputEncoding = new UTF8Encoding(false);
        Console.WriteLine("@NTPODS {\"event\":\"status\",\"connected\":true,\"aacp\":true,\"mic\":false,\"anc\":2,\"left\":80,\"right\":81,\"case\":-1,\"hci_ready\":true}");
        Console.Error.WriteLine("test diagnostic");
        string line;
        while ((line = Console.ReadLine()) != null) {
            if (line == "{\"cmd\":\"quit\"}") return;
            Console.WriteLine("received:" + line);
        }
    }
}
'@
    $transport = New-Object NTPodsIF820Host
    $transport.Start($fakeExe, 'COM4000', 'COM4001')
    $transport.Send('{"cmd":"anc","mode":4}')
    $seen = New-Object 'System.Collections.Generic.List[string]'
    $deadline = [DateTime]::UtcNow.AddSeconds(5)
    do {
        $line = $transport.ReadLine()
        if ($null -ne $line) { $seen.Add($line) }
        else { Start-Sleep -Milliseconds 20 }
    } while ($seen.Count -lt 3 -and [DateTime]::UtcNow -lt $deadline)
    if (@($seen | Where-Object { $_ -like '@NTPODS *' }).Count -ne 1) { throw 'Host stdout event was not delivered.' }
    if (-not $seen.Contains('[host] test diagnostic')) { throw 'Host stderr was not delivered.' }
    if (-not $seen.Contains('received:{"cmd":"anc","mode":4}')) { throw 'Host stdin command was not delivered exactly.' }
    $transport.Send('{"cmd":"quit"}')
    $deadline = [DateTime]::UtcNow.AddSeconds(3)
    while ($transport.Running -and [DateTime]::UtcNow -lt $deadline) { Start-Sleep -Milliseconds 20 }
    if ($transport.Running -or $transport.ExitCode -ne 0) { throw 'Host did not exit cleanly after quit.' }
    Write-Output 'IF820 panel process integration test passed (hidden child, stdout/stderr, stdin JSON, graceful shutdown; no ports opened).'
} finally {
    if ($null -ne $transport) { $transport.Dispose() }
    # Only remove the exact files created above, without recursive deletion.
    if (Test-Path -LiteralPath $fakeExe) { Remove-Item -LiteralPath $fakeExe -Force }
    if (Test-Path -LiteralPath $testDir) { Remove-Item -LiteralPath $testDir -Force }
}
