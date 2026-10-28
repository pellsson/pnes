# fps.ps1 <exe> [seconds] : runs <exe> smb.nes headless pinned to one core, prints median FPS.
param([string]$exe, [int]$seconds = 8)
$psi = New-Object System.Diagnostics.ProcessStartInfo
$psi.FileName = (Resolve-Path $exe).Path
$psi.Arguments = 'smb.nes'
$psi.RedirectStandardOutput = $true
$psi.UseShellExecute = $false
$p = [System.Diagnostics.Process]::Start($psi)
$p.ProcessorAffinity = [IntPtr]4
$p.PriorityClass = 'High'
$vals = @()
$deadline = (Get-Date).AddSeconds($seconds + 1)
while ((Get-Date) -lt $deadline) {
    $l = $p.StandardOutput.ReadLine()
    if ($l -match 'FPS: (\d+)') { $vals += [int]$Matches[1] }
}
$p.Kill()
$vals = $vals | Select-Object -Skip 1 | Sort-Object
"{0,-28} median {1,8}  min {2,8}  max {3,8}" -f (Split-Path $exe -Leaf), $vals[[int]($vals.Count / 2)], $vals[0], $vals[-1]
