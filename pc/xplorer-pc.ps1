# XPLORER + - (c) 2026 cedsaill
# XPLORER PC : donne a TA console PS5, et a elle seule, l'acces aux disques de ce PC.
#
# - Rien ne tourne tant que tu ne lances pas "XPLORER PC.cmd". Fermer la fenetre coupe tout.
# - Seuls les appareils du reseau de la maison peuvent se connecter (pas Internet).
# - Une console ne voit rien tant que tu ne l'as pas acceptee ici (taper OUI). Elle recoit alors
#   une cle secrete aleatoire (256 bits) ; toute demande sans une cle acceptee est refusee.
# - Les consoles acceptees sont dans %APPDATA%\XPLORER PC\consoles-autorisees.txt (propre a
#   chaque PC, jamais a cote de ce fichier) : supprimer une ligne ou le fichier retire l'acces.
# - Le dossier Windows et les dossiers des programmes ne peuvent pas etre modifies.

param([int]$Port = 5060)
$ErrorActionPreference = 'Stop'
$Here = Split-Path -Parent $MyInvocation.MyCommand.Path
$KeyDir = Join-Path $env:APPDATA 'XPLORER PC'
if (-not (Test-Path $KeyDir)) { [void](New-Item -ItemType Directory -Path $KeyDir) }
$KeyFile = Join-Path $KeyDir 'consoles-autorisees.txt'
$OldKeyFile = Join-Path $Here 'consoles-autorisees.txt'    # ancien emplacement : repris une fois
if ((Test-Path $OldKeyFile) -and -not (Test-Path $KeyFile)) { Move-Item -Path $OldKeyFile -Destination $KeyFile }
$IdFile = Join-Path $KeyDir 'identifiant.txt'              # identifiant aleatoire de ce PC (annonce)
if (-not (Test-Path $IdFile)) {
  $rb = New-Object byte[] 16
  [Security.Cryptography.RandomNumberGenerator]::Create().GetBytes($rb)
  Set-Content -Path $IdFile -Value (-join ($rb | ForEach-Object { $_.ToString('x2') })) -Encoding ASCII
}
$PcId = (@(Get-Content $IdFile)[0]).Trim()
try { $Host.UI.RawUI.WindowTitle = 'XPLORER PC' } catch {}

# ---------- fonctions communes (fenetre principale et fils de service) ----------
$Common = @'
function Read-Line($s) {
  $ms = New-Object IO.MemoryStream
  while ($true) {
    $c = $s.ReadByte()
    if ($c -lt 0) { return $null }
    if ($c -eq 10) { break }
    $ms.WriteByte([byte]$c)
    if ($ms.Length -gt 4096) { return $null }
  }
  [Text.Encoding]::UTF8.GetString($ms.ToArray())
}
function Send-Text($s, [string]$t) { $b = [Text.Encoding]::UTF8.GetBytes($t); $s.Write($b, 0, $b.Length); $s.Flush() }
'@
Invoke-Expression $Common

# ---------- une demande de la console (dans son propre fil) ----------
$Handler = @'
$client = $args[0]
$parts = $args[1]
$from = $args[2]
$log = $args[3]
$s = $client.GetStream()
$s.ReadTimeout = 60000
$s.WriteTimeout = 60000
$res = 'OK'
function Conv-Path([string]$v) {
  if ($v -eq '') { return '' }
  if ($v -notmatch '^[A-Za-z]:(/.*)?$') { throw 'chemin' }
  foreach ($seg in $v.Split('/')) { if ($seg -eq '..' -or $seg -eq '.') { throw 'chemin' } }
  $w = $v.Replace('/', '\')
  if ($w.Length -eq 2) { $w += '\' }
  return $w
}
function Is-Root([string]$w) { $w.Length -le 3 }
function Is-Sys([string]$w) {
  $w = $w.TrimEnd('\') + '\'
  foreach ($d in @($env:SystemRoot, $env:ProgramFiles, ${env:ProgramFiles(x86)}, $env:ProgramData, $env:ProgramW6432)) {
    if ($d -and $w.StartsWith($d.TrimEnd('\') + '\', [StringComparison]::OrdinalIgnoreCase)) { return $true }
  }
  return $false
}
function Unix($dt) { [long]([DateTimeOffset]$dt.ToUniversalTime()).ToUnixTimeSeconds() }
function Du([string]$w, [ref]$files) {
  [long]$t = 0
  try {
    foreach ($e in (New-Object IO.DirectoryInfo($w)).EnumerateFileSystemInfos()) {
      if ($e.Attributes -band [IO.FileAttributes]::ReparsePoint) { continue }
      if ($e.Attributes -band [IO.FileAttributes]::Directory) { $t += Du $e.FullName $files }
      else { $t += $e.Length; $files.Value++ }
    }
  } catch {}
  return $t
}
$cmd = $parts[1]
$shown = $parts[2]
try {
  $p = Conv-Path $parts[2]
  $shown = if ($p) { $p } else { 'liste des disques' }
  switch ($cmd) {
    'INFO' { Send-Text $s ("OK " + $env:COMPUTERNAME + "`n") }
    'LIST' {
      $sb = New-Object Text.StringBuilder
      if ($p -eq '') {
        foreach ($d in [IO.DriveInfo]::GetDrives()) { if ($d.IsReady) { [void]$sb.Append('d ' + $d.Name.Substring(0, 2) + "`n") } }
      } else {
        $hs = [IO.FileAttributes]::Hidden -bor [IO.FileAttributes]::System
        foreach ($e in (New-Object IO.DirectoryInfo($p)).EnumerateFileSystemInfos()) {
          if (($e.Attributes -band $hs) -eq $hs) { continue }
          $k = if ($e.Attributes -band [IO.FileAttributes]::Directory) { 'd' } else { 'f' }
          [void]$sb.Append($k + ' ' + $e.Name + "`n")
        }
      }
      Send-Text $s ("OK`n" + $sb.ToString())
    }
    'STAT' {
      if ($p -eq '' -or [IO.Directory]::Exists($p)) {
        $t = if ($p -eq '' -or (Is-Root $p)) { 0 } else { Unix ([IO.Directory]::GetLastWriteTime($p)) }
        Send-Text $s "OK d 0 $t`n"
      } elseif ([IO.File]::Exists($p)) {
        $fi = New-Object IO.FileInfo($p)
        Send-Text $s ("OK f " + $fi.Length + " " + (Unix $fi.LastWriteTime) + "`n")
      } else { Send-Text $s "ERR absent`n" }
    }
    'DF' {
      $d = New-Object IO.DriveInfo($p.Substring(0, 2))
      Send-Text $s ("OK " + $d.AvailableFreeSpace + " " + $d.TotalSize + "`n")
    }
    'DU' {
      $n = 0
      if ([IO.File]::Exists($p)) { Send-Text $s ("OK " + (New-Object IO.FileInfo($p)).Length + " 1`n") }
      else { $t = Du $p ([ref]$n); Send-Text $s "OK $t $n`n" }
    }
    'READ' {
      $off = [long]$parts[3]; $len = [int]$parts[4]
      if ($len -le 0 -or $len -gt 8388608) { throw 'taille' }
      $f = New-Object IO.FileStream($p, 'Open', 'Read', 'ReadWrite')
      try {
        [void]$f.Seek($off, 'Begin')
        $b = New-Object byte[] $len
        $got = 0
        while ($got -lt $len) { $k = $f.Read($b, $got, $len - $got); if ($k -le 0) { break }; $got += $k }
        Send-Text $s "OK $got`n"
        $s.Write($b, 0, $got)
      } finally { $f.Close() }
    }
    'GET' {
      $f = New-Object IO.FileStream($p, 'Open', 'Read', 'ReadWrite', 1048576)
      try { $res = "OK " + $f.Length; Send-Text $s ("OK " + $f.Length + "`n"); $f.CopyTo($s, 1048576); $s.Flush() } finally { $f.Close() }
    }
    'PUT' {
      $size = [long]$parts[3]
      $res = "OK $size"
      if ($p -eq '' -or (Is-Root $p) -or (Is-Sys $p)) { throw 'protege' }
      if ([IO.File]::Exists($p) -or [IO.Directory]::Exists($p)) { throw 'existe' }
      $f = New-Object IO.FileStream($p, 'CreateNew', 'Write', 'None', 1048576)
      $ok = $false
      try {
        Send-Text $s "OK`n"
        $b = New-Object byte[] 1048576
        [long]$left = $size
        while ($left -gt 0) {
          $want = [int][Math]::Min([long]$b.Length, $left)
          $k = $s.Read($b, 0, $want)
          if ($k -le 0) { throw 'coupe' }
          $f.Write($b, 0, $k)
          $left -= $k
        }
        $f.Close()
        $ok = $true
        Send-Text $s "OK`n"
      } finally {
        if (-not $ok) { $f.Close(); try { [IO.File]::Delete($p) } catch {} }
      }
    }
    'MKDIR' {
      if ($p -eq '' -or (Is-Root $p) -or (Is-Sys $p)) { throw 'protege' }
      if ([IO.File]::Exists($p) -or [IO.Directory]::Exists($p)) { throw 'existe' }
      [void][IO.Directory]::CreateDirectory($p)
      Send-Text $s "OK`n"
    }
    'DEL' {
      if ($p -eq '' -or (Is-Root $p) -or (Is-Sys $p)) { throw 'protege' }
      if ([IO.Directory]::Exists($p)) { [IO.Directory]::Delete($p, $true) }
      elseif ([IO.File]::Exists($p)) { [IO.File]::SetAttributes($p, 'Normal'); [IO.File]::Delete($p) }
      else { throw 'absent' }
      Send-Text $s "OK`n"
    }
    'REN' {
      $nn = $parts[3]
      $shown = "$p  ->  $nn"
      if ($p -eq '' -or (Is-Root $p) -or (Is-Sys $p)) { throw 'protege' }
      if (-not $nn -or $nn.IndexOfAny([char[]]'\/:*?"<>|') -ge 0 -or $nn -eq '.' -or $nn -eq '..') { throw 'nom' }
      $to = Join-Path ([IO.Path]::GetDirectoryName($p)) $nn
      if ([IO.File]::Exists($to) -or [IO.Directory]::Exists($to)) { throw 'existe' }
      if ([IO.Directory]::Exists($p)) { [IO.Directory]::Move($p, $to) } else { [IO.File]::Move($p, $to) }
      Send-Text $s "OK`n"
    }
    default { throw 'commande' }
  }
} catch {
  $m = $_.Exception.Message
  if ($_.Exception.InnerException) { $m = $_.Exception.InnerException.Message }
  if ($_.Exception -is [UnauthorizedAccessException] -or $m -match 'denied|refus') { $m = 'acces' }
  $m = ($m -replace '[\r\n\t]', ' ')
  $res = "ERR $m"
  try { Send-Text $s "ERR $m`n" } catch {}
} finally {
  $client.Close()
  $log.Enqueue("$from`t$cmd`t$shown`t$res")
}
'@

# ---------- fenetre principale ----------
function Load-Keys {
  if (-not (Test-Path $KeyFile)) { return ,@() }
  ,@(Get-Content $KeyFile | ForEach-Object { ($_ -split '\s+')[0] } | Where-Object { $_ -match '^[0-9a-f]{64}$' })
}
function Test-Local([Net.IPAddress]$a) {
  if ($a.IsIPv4MappedToIPv6) { $a = $a.MapToIPv4() }
  $b = $a.GetAddressBytes()
  if ($b.Length -ne 4) { return $false }
  return ($b[0] -eq 10) -or ($b[0] -eq 192 -and $b[1] -eq 168) -or ($b[0] -eq 172 -and $b[1] -ge 16 -and $b[1] -le 31)
}
function Get-LocalAddresses {
  $l = New-Object Collections.ArrayList
  foreach ($ni in [Net.NetworkInformation.NetworkInterface]::GetAllNetworkInterfaces()) {
    if ($ni.OperationalStatus -ne 'Up') { continue }
    foreach ($u in $ni.GetIPProperties().UnicastAddresses) {
      if ($u.Address.AddressFamily -ne 'InterNetwork' -or -not $u.IPv4Mask -or -not (Test-Local $u.Address)) { continue }
      [void]$l.Add($u)
    }
  }
  return $l.ToArray()
}
function Get-Broadcasts {
  $l = New-Object Collections.ArrayList
  [void]$l.Add('255.255.255.255')
  foreach ($u in (Get-LocalAddresses)) {
    $a = $u.Address.GetAddressBytes(); $m = $u.IPv4Mask.GetAddressBytes()
    $bc = for ($i = 0; $i -lt 4; $i++) { $a[$i] -bor (255 -bxor $m[$i]) }
    [void]$l.Add(($bc -join '.'))
  }
  return $l.ToArray()
}
function Size([long]$n) {
  if ($n -ge 1GB) { return '{0:N1} Go' -f ($n / 1GB) }
  if ($n -ge 1MB) { return '{0:N1} Mo' -f ($n / 1MB) }
  if ($n -ge 1KB) { return '{0:N0} Ko' -f ($n / 1KB) }
  return "$n o"
}
function Say([string]$text, [string]$color = 'Gray') {
  Write-Host ('  ' + (Get-Date -Format 'HH:mm:ss') + '  ') -NoNewline -ForegroundColor DarkGray
  Write-Host $text -ForegroundColor $color
}
function Show-Header {
  Clear-Host
  $line = '  ' + ('=' * 74)
  Write-Host ''
  Write-Host $line -ForegroundColor DarkGreen
  Write-Host '   XPLORER PC' -NoNewline -ForegroundColor Green
  Write-Host '   -  les disques de ce PC dans XPLORER + sur ta PS5' -ForegroundColor Gray
  Write-Host $line -ForegroundColor DarkGreen
  $ips = (Get-LocalAddresses | ForEach-Object { $_.Address.ToString() }) -join ', '
  $drives = ([IO.DriveInfo]::GetDrives() | Where-Object { $_.IsReady } | ForEach-Object { $_.Name.Substring(0, 2) }) -join '  '
  Write-Host ('   Ce PC              : ' + $env:COMPUTERNAME + '   (' + $(if ($ips) { $ips } else { 'pas de reseau local' }) + ')')
  Write-Host ('   Disques partages   : ' + $drives)
  Write-Host ('   Consoles acceptees : ' + $script:Keys.Count + $(if ($script:Keys.Count -eq 0) { '   (la premiere demandera OUI ici)' } else { '' }))
  Write-Host  '   Proteges           : Windows, Program Files, ProgramData, racine des disques'
  Write-Host  '   Acces              : reseau de la maison uniquement, cle secrete par console'
  Write-Host ''
  Write-Host  '   Sur la PS5 : XPLORER +  >  "PC"' -ForegroundColor Cyan
  Write-Host  '   Fermer cette fenetre (ou Ctrl+C) coupe tout acces.' -ForegroundColor DarkGray
  Write-Host ('  ' + ('-' * 30) + ' Activite ' + ('-' * 34)) -ForegroundColor DarkGreen
}
function Pair($c, $ip) {
  $s = $c.GetStream()
  Write-Host ''
  Say "La console $ip demande l'acces aux disques de ce PC." 'Yellow'
  try { [Console]::Beep(880, 250) } catch {}
  while ([Console]::KeyAvailable) { [void][Console]::ReadKey($true) }
  Write-Host '            Tape OUI (en majuscules) puis Entree pour accepter, autre chose pour refuser : ' -NoNewline -ForegroundColor Yellow
  $r = [Console]::ReadLine()
  if ($r -cne 'OUI') {
    try { Send-Text $s "ERR refuse`n" } catch {}
    $c.Close()
    Say "Console $ip refusee." 'Red'
    return
  }
  $b = New-Object byte[] 32
  [Security.Cryptography.RandomNumberGenerator]::Create().GetBytes($b)
  $k = -join ($b | ForEach-Object { $_.ToString('x2') })
  try {
    Send-Text $s ("OK $k " + $env:COMPUTERNAME + "`n")
    Add-Content -Path $KeyFile -Value ("$k $ip " + (Get-Date -Format s)) -Encoding ASCII
    $script:Keys = Load-Keys
    Say "Console $ip acceptee : elle voit maintenant les disques de ce PC." 'Green'
  } catch { Say "La console $ip ne repond plus : rien n'a ete enregistre." 'Red' }
  $c.Close()
}
$Labels = @{ LIST = 'Ouvre'; GET = 'Envoie a la console'; PUT = 'Recoit de la console'; DEL = 'Supprime';
             REN = 'Renomme'; MKDIR = 'Cree le dossier'; READ = 'Lit (apercu)' }
$Reasons = @{ acces = 'acces refuse par Windows'; protege = 'dossier protege'; existe = 'existe deja';
              absent = 'introuvable'; coupe = 'transfert interrompu, rien n a ete garde'; chemin = 'chemin refuse'; nom = 'nom invalide' }
$lastShown = ''
function Show-Activity([string]$e) {
  $f = $e.Split("`t")
  if ($f.Count -lt 4 -or -not $Labels.ContainsKey($f[1])) { return }
  $label = $Labels[$f[1]]
  $text = '{0,-15} {1,-21} {2}' -f $f[0], $label, $f[2]
  if ($f[1] -eq 'READ' -and $text -eq $script:lastShown) { return }   # apercu lu par morceaux : une seule ligne
  $script:lastShown = $text
  if ($f[3] -like 'ERR*') {
    $why = $f[3].Substring(4)
    if ($Reasons.ContainsKey($why)) { $why = $Reasons[$why] }
    Say "$text   ->  echec : $why" 'Red'
  } elseif (($f[1] -eq 'GET' -or $f[1] -eq 'PUT') -and $f[3] -match '^OK (\d+)$') {
    Say ("$text   (" + (Size ([long]$Matches[1])) + ')') 'Green'
  } elseif ($f[1] -eq 'DEL') { Say $text 'Yellow' }
  else { Say $text 'Gray' }
}

try {
  $listener = New-Object Net.Sockets.TcpListener([Net.IPAddress]::Any, $Port)
  $listener.Start()
} catch {
  Write-Host ''
  Write-Host "  XPLORER PC est deja ouvert (le port $Port est occupe)." -ForegroundColor Red
  Write-Host '  Ferme l autre fenetre XPLORER PC, puis relance celle-ci.' -ForegroundColor Red
  exit 1
}
$Keys = Load-Keys
$udp = New-Object Net.Sockets.UdpClient
$udp.EnableBroadcast = $true
$beacon = [Text.Encoding]::ASCII.GetBytes("XPLORERPC 1 $Port $PcId")
$pool = [RunspaceFactory]::CreateRunspacePool(1, 8)
$pool.Open()
$jobs = New-Object Collections.ArrayList
$log = New-Object 'Collections.Concurrent.ConcurrentQueue[string]'
$lastBeacon = [DateTime]::MinValue
$lastNet = [DateTime]::MinValue
$refused = @{}

Show-Header
Say 'Pret. En attente de la console...' 'Green'

try {
  while ($true) {
    if (([DateTime]::Now - $lastNet).TotalSeconds -ge 30) { $targets = Get-Broadcasts; $lastNet = [DateTime]::Now }
    if (([DateTime]::Now - $lastBeacon).TotalSeconds -ge 2) {
      foreach ($t in $targets) { try { [void]$udp.Send($beacon, $beacon.Length, $t, 5061) } catch {} }
      $lastBeacon = [DateTime]::Now
    }
    $e = $null
    while ($log.TryDequeue([ref]$e)) { Show-Activity $e }
    for ($i = $jobs.Count - 1; $i -ge 0; $i--) {
      if ($jobs[$i].H.IsCompleted) { try { [void]$jobs[$i].P.EndInvoke($jobs[$i].H) } catch {}; $jobs[$i].P.Dispose(); $jobs.RemoveAt($i) }
    }
    if (-not $listener.Pending()) { Start-Sleep -Milliseconds 30; continue }
    $c = $listener.AcceptTcpClient()
    try {
      $ip = $c.Client.RemoteEndPoint.Address
      if ($ip.IsIPv4MappedToIPv6) { $ip = $ip.MapToIPv4() }
      if (-not (Test-Local $ip)) { $c.Close(); continue }
      $c.ReceiveTimeout = 5000
      $line = Read-Line $c.GetStream()
      if ($null -eq $line) { $c.Close(); continue }
      $parts = $line.Split("`t")
      if ($parts.Count -lt 2) { $c.Close(); continue }
      if ($parts[1] -eq 'PAIR') { Pair $c $ip; continue }
      if ($Keys -cnotcontains $parts[0]) {
        try { Send-Text $c.GetStream() "ERR cle`n" } catch {}
        $c.Close()
        $ipt = $ip.ToString()
        if (-not $refused.ContainsKey($ipt) -or ([DateTime]::Now - $refused[$ipt]).TotalSeconds -ge 30) {
          Say "Console $ipt refusee : elle n'est pas acceptee sur ce PC. Sur la PS5, rouvre `"PC`" pour demander l'acces (OUI ici)." 'Red'
          $refused[$ipt] = [DateTime]::Now
        }
        continue
      }
      $ps = [PowerShell]::Create()
      $ps.RunspacePool = $pool
      [void]$ps.AddScript($Common + "`n" + $Handler).AddArgument($c).AddArgument($parts).AddArgument($ip.ToString()).AddArgument($log)
      [void]$jobs.Add(@{ P = $ps; H = $ps.BeginInvoke() })
    } catch { try { $c.Close() } catch {} }
  }
} finally {
  $listener.Stop()
  $udp.Close()
  $pool.Close()
}
