# Streams a (very large) xenia.log and writes a compact report:
#  - every file-open / content line, with its line number
#  - per block of lines, the counts of each kernel call name (block size from -Block)
param([string]$Root, [int]$Block = 2000000)
$Status = Join-Path $Root "nfsc-build-status.txt"
function Say($t) { "$(Get-Date -Format 'HH:mm:ss') $t" | Add-Content $Status }
$log = Join-Path $Root "xenia.log"
$out = Join-Path $Root "xenia-report.txt"
Add-Type -TypeDefinition @"
using System; using System.IO; using System.Collections.Generic; using System.Text.RegularExpressions;
public static class XeFilter {
  public static void Run(string log, string outPath, long block) {
    var call = new Regex(@"([A-Za-z_][A-Za-z0-9_]{3,})\(");
    var files = new Regex(@"NtCreateFile|NtOpenFile|XamContent|NtQueryFullAttributesFile|NtQueueApc|XNotify|XMsg|ExCreateThread|NtSetEvent\(|KeSetEvent");
    using (var sr = new StreamReader(log, System.Text.Encoding.UTF8, false, 1 << 20))
    using (var w = new StreamWriter(outPath)) {
      var counts = new Dictionary<string, long>();
      string line; long n = 0; long fileLines = 0;
      while ((line = sr.ReadLine()) != null) {
        n++;
        if (line.Length > 400) line = line.Substring(0, 400);
        var m = call.Match(line);
        if (m.Success) { string k = m.Groups[1].Value; long c; counts.TryGetValue(k, out c); counts[k] = c + 1; }
        if ((line.IndexOf("NtCreateFile") >= 0 || line.IndexOf("NtOpenFile") >= 0 || line.IndexOf("XamContent") >= 0 || line.IndexOf("ExCreateThread") >= 0 || line.IndexOf("NtQueueApc") >= 0 || (line.IndexOf("XNotify") >= 0 && line.IndexOf("XNotifyGetNext") < 0) || line.IndexOf("XMsg") >= 0 || line.IndexOf("File") >= 0 && line.IndexOf("ound") >= 0) && fileLines < 30000) {
          w.WriteLine(n + ": " + line); fileLines++;
        }
        if (n % block == 0) {
          var l = new List<KeyValuePair<string,long>>(counts); l.Sort((a,b)=>b.Value.CompareTo(a.Value));
          w.Write("== block ending " + n + ":");
          for (int i = 0; i < l.Count && i < 40; i++) w.Write(" " + l[i].Key + "=" + l[i].Value);
          w.WriteLine(); counts.Clear();
        }
      }
      w.WriteLine("== total lines " + n);
    }
  }
}
"@
Say "Filtering xenia.log ($([int]((Get-Item $log).Length/1MB)) MB)"
[XeFilter]::Run($log, $out, $Block)
Say "Xenia report written ($([int]((Get-Item $out).Length/1KB)) KB)"
