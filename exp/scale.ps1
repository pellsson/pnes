# scale.ps1 <exe> <cpu list> : runs one fbench per cpu concurrently, prints mean of medians.
param([string]$exe, [int[]]$cpus)
$procs = foreach ($c in $cpus) {
    $psi = New-Object System.Diagnostics.ProcessStartInfo
    $psi.FileName = (Resolve-Path $exe).Path
    $psi.Arguments = "300000 3 $c"
    $psi.RedirectStandardOutput = $true
    $psi.UseShellExecute = $false
    [System.Diagnostics.Process]::Start($psi)
}
$meds = foreach ($p in $procs) {
    $o = $p.StandardOutput.ReadToEnd(); $p.WaitForExit()
    if ($o -match 'median\s+([\d.]+)') { [double]$Matches[1] }
}
$m = ($meds | Measure-Object -Average -Minimum -Maximum)
"{0,4} procs: ns/frame avg {1,7:N1} min {2,7:N1} max {3,7:N1}  => {4,10:N0} fps total" -f $cpus.Count, $m.Average, $m.Minimum, $m.Maximum, ($cpus.Count * 1e9 / $m.Average)
