param([string]$ScriptPath, [string]$OutDir, [string]$DllPath = (Join-Path $PSScriptRoot 'ui_harness.dll'))
$ErrorActionPreference = 'Stop'
if (-not (Test-Path $DllPath)) { throw "找不到 ui_harness.dll: $DllPath，请先运行 build.ps1" }
$def = @'
using System; using System.Runtime.InteropServices; using System.Text;
public class H {
  [DllImport(@"__DLL__", CallingConvention=CallingConvention.Cdecl)] public static extern void harness_init();
  [DllImport(@"__DLL__", CallingConvention=CallingConvention.Cdecl)] public static extern void harness_key(int key, int type);
  [DllImport(@"__DLL__", CallingConvention=CallingConvention.Cdecl)] public static extern void harness_settle(int ms);
  [DllImport(@"__DLL__", CallingConvention=CallingConvention.Cdecl)] public static extern IntPtr harness_fb_ptr();
  [DllImport(@"__DLL__", CallingConvention=CallingConvention.Cdecl)] public static extern int harness_flush_count();
  [DllImport(@"__DLL__", CallingConvention=CallingConvention.Cdecl)] public static extern int harness_scr();
  [DllImport(@"__DLL__", CallingConvention=CallingConvention.Cdecl)] public static extern int harness_dialog();
  [DllImport(@"__DLL__", CallingConvention=CallingConvention.Cdecl)] public static extern int harness_dirty();
  [DllImport(@"__DLL__", CallingConvention=CallingConvention.Cdecl)] public static extern void harness_debug(byte[] buf, int cap);
  [DllImport(@"__DLL__", CallingConvention=CallingConvention.Cdecl)] public static extern void harness_ble_set(int what, int value);
  [DllImport(@"__DLL__", CallingConvention=CallingConvention.Cdecl)] public static extern int harness_vault_count();
  [DllImport(@"__DLL__", CallingConvention=CallingConvention.Cdecl)] public static extern int harness_compact_count();
  [DllImport(@"__DLL__", CallingConvention=CallingConvention.Cdecl)] public static extern IntPtr harness_record_title(int i);
  [DllImport(@"__DLL__", CallingConvention=CallingConvention.Cdecl)] public static extern void harness_set_str(int what, byte[] s);
  [DllImport(@"__DLL__", CallingConvention=CallingConvention.Cdecl)] public static extern void harness_open_gen(int origin);
  [DllImport(@"__DLL__", CallingConvention=CallingConvention.Cdecl)] public static extern void harness_fmt_probe(byte[] outbuf, int n, int which);
  [DllImport(@"__DLL__", CallingConvention=CallingConvention.Cdecl)] public static extern void harness_fmt_diy(byte[] outbuf, int n, int v);
  [DllImport(@"__DLL__", CallingConvention=CallingConvention.Cdecl)] public static extern void harness_render_now();
}
'@
$def = $def.Replace('__DLL__', $DllPath.Replace('\', '/'))
Add-Type -TypeDefinition $def
$lines = [System.IO.File]::ReadAllLines($ScriptPath, [System.Text.Encoding]::UTF8)
$utf8 = [System.Text.Encoding]::UTF8
foreach ($line in $lines) {
  if ($line.Length -eq 0) { continue }
  $sp = $line.IndexOf(' ')
  if ($sp -lt 0) { $cmd = $line; $rest = '' } else { $cmd = $line.Substring(0, $sp); $rest = $line.Substring($sp + 1) }
  switch ($cmd) {
    'init' { [H]::harness_init(); Write-Output 'OK init' }
    'key' { $p = $rest.Split(' '); [H]::harness_key([int]$p[0], [int]$p[1]); Write-Output 'OK key' }
    'settle' { [H]::harness_settle([int]$rest.Trim()); Write-Output 'OK settle' }
    'ble' { $p = $rest.Split(' '); [H]::harness_ble_set([int]$p[0], [int]$p[1]); Write-Output 'OK ble' }
    'str' { $p = $rest.Split(' ', 2); [H]::harness_set_str([int]$p[0], $utf8.GetBytes($p[1])); Write-Output 'OK str' }
    'shot' {
      $name = $rest.Trim()
      $bytes = New-Object byte[] 25600
      [System.Runtime.InteropServices.Marshal]::Copy([H]::harness_fb_ptr(), $bytes, 0, 25600)
      [System.IO.File]::WriteAllBytes((Join-Path $OutDir ($name + '.raw')), $bytes)
      Write-Output ('SHOT ' + $name)
    }
    'opengen' { [H]::harness_open_gen([int]$rest.Trim()); Write-Output 'OK opengen' }
    'fmtprobe' { $b = New-Object byte[] 128; [H]::harness_fmt_probe($b, 128, [int]$rest.Trim()); Write-Output ('FMT ' + $utf8.GetString($b).Split([char]0)[0]) }
    'fmtint' { $b = New-Object byte[] 128; [H]::harness_fmt_diy($b, 128, [int]$rest.Trim()); Write-Output ('INT ' + $utf8.GetString($b).Split([char]0)[0]) }
    'render' { [H]::harness_render_now(); Write-Output 'OK render' }
    'dbg' {
      $buf = New-Object byte[] 1024
      [H]::harness_debug($buf, 1024)
      $s = $utf8.GetString($buf)
      $z = $s.IndexOf([char]0)
      if ($z -ge 0) { $s = $s.Substring(0, $z) }
      Write-Output ('DBG ' + $s)
    }
    'stat' {
      Write-Output ('STAT flush=' + [H]::harness_flush_count() + ' vc=' + [H]::harness_vault_count() + ' compact=' + [H]::harness_compact_count() + ' scr=' + [H]::harness_scr() + ' dlg=' + [H]::harness_dialog() + ' dirty=' + [H]::harness_dirty())
    }
    'title' {
      $ptr = [H]::harness_record_title([int]$rest.Trim())
      $sb = New-Object System.Text.StringBuilder
      for ($i = 0; $i -lt 400; $i++) { $b = [System.Runtime.InteropServices.Marshal]::ReadByte($ptr, $i); if ($b -eq 0) { break }; $arr = New-Object byte[] 1; $arr[0] = $b; [void]$sb.Append($utf8.GetString($arr)) }
      Write-Output ('TITLE ' + $sb.ToString())
    }
    default { Write-Output ('BAD ' + $line) }
  }
}