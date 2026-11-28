param([string]$Tv = '192.168.1.66', [switch]$Probe, [switch]$Check)
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Windows.Forms
Add-Type -AssemblyName System.Drawing
Add-Type -TypeDefinition @"
using System;
using System.Net.WebSockets;
using System.Net.Http;
using System.Security.Cryptography;
public static class AuTvSocket {
 public static string SeenFingerprint;
 public static HttpClient CreateHttp(string expected) {
  var handler = new HttpClientHandler();
  handler.ServerCertificateCustomValidationCallback = (request, certificate, chain, errors) => {
   if (certificate == null || string.IsNullOrEmpty(expected)) return false;
   using (var sha = SHA256.Create()) return string.Equals(expected, Convert.ToHexString(sha.ComputeHash(certificate.RawData)), StringComparison.OrdinalIgnoreCase);
  };
  var client = new HttpClient(handler); client.Timeout = TimeSpan.FromSeconds(5); return client;
 }
 public static ClientWebSocket Create(string expected) {
  var socket = new ClientWebSocket();
  socket.Options.RemoteCertificateValidationCallback = (sender, certificate, chain, errors) => {
   if (certificate == null) return false;
   using (var sha = SHA256.Create()) SeenFingerprint = Convert.ToHexString(sha.ComputeHash(certificate.GetRawCertData()));
   return string.IsNullOrEmpty(expected) || string.Equals(expected, SeenFingerprint, StringComparison.OrdinalIgnoreCase);
  };
  return socket;
 }
}
"@
if ($Check) { $client = [AuTvSocket]::CreateHttp('test'); $client.Dispose(); Write-Output 'KEYBOARD_COMPILE_OK_NO_NETWORK'; exit 0 }
$projectRoot = Split-Path (Split-Path $PSScriptRoot -Parent) -Parent
$stateDirectory = Join-Path $projectRoot 'local/browser-input'
New-Item -ItemType Directory -Force $stateDirectory | Out-Null
$address = [System.Net.IPAddress]::Parse($Tv)
if ($address.AddressFamily -ne [System.Net.Sockets.AddressFamily]::InterNetwork -or $Tv -ne '192.168.1.66') { throw 'This keyboard is scoped to the project TV, 192.168.1.66.' }
$pinPath = Join-Path $stateDirectory 'tv-certificate-sha256.txt'
$script:Socket = $null
$script:Paired = $false
$script:PairToken = $null
function Set-Status([string]$Text) {
 if ($script:StatusLabel) { $script:StatusLabel.Text = $Text; [System.Windows.Forms.Application]::DoEvents() }
 elseif ($Probe) { Write-Output $Text }
}
function Read-Message([int]$Seconds = 45) {
 $buffer = [byte[]]::new(8192)
 $stream = [System.IO.MemoryStream]::new()
 $cancel = [System.Threading.CancellationTokenSource]::new([TimeSpan]::FromSeconds($Seconds))
 try {
  do {
   $part = $script:Socket.ReceiveAsync([ArraySegment[byte]]::new($buffer), $cancel.Token).GetAwaiter().GetResult()
   if ($part.MessageType -eq [System.Net.WebSockets.WebSocketMessageType]::Close) { throw 'TV closed the keyboard connection.' }
   if ($stream.Length + $part.Count -gt 65536) { throw 'TV reply exceeded its size bound.' }
   $stream.Write($buffer,0,$part.Count)
  } while (-not $part.EndOfMessage)
  return [System.Text.Encoding]::UTF8.GetString($stream.ToArray()) | ConvertFrom-Json
 } finally { $cancel.Dispose(); $stream.Dispose() }
}
function Connect-Keyboard {
 if ($script:Paired -and $script:Socket.State -eq [System.Net.WebSockets.WebSocketState]::Open) { return }
 if ($script:Socket) { $script:Socket.Dispose() }
 Set-Status 'Connecting... accept AU8000 PC Keyboard on the TV if prompted.'
 $pin = if (Test-Path -LiteralPath $pinPath) { (Get-Content -LiteralPath $pinPath -Raw).Trim() } else { '' }
 $script:Socket = [AuTvSocket]::Create($pin)
 $name = [Convert]::ToBase64String([System.Text.Encoding]::UTF8.GetBytes('AU8000 PC Keyboard'))
 $cancel = [System.Threading.CancellationTokenSource]::new([TimeSpan]::FromSeconds(10))
 try { [void]$script:Socket.ConnectAsync([Uri]("wss://${Tv}:8002/api/v2/channels/samsung.remote.control?name=$name"),$cancel.Token).GetAwaiter().GetResult() }
 finally { $cancel.Dispose() }
 # Public server-certificate pin only. Session tokens and typed text are never saved.
 if (-not $pin) { [System.IO.File]::WriteAllText($pinPath,[AuTvSocket]::SeenFingerprint) }
 $script:Paired = $false
 $deadline = [DateTime]::UtcNow.AddSeconds(60)
 while ([DateTime]::UtcNow -lt $deadline) {
  $message = Read-Message 45
  if ($message.event -eq 'ms.channel.connect') { $script:PairToken = [string]$message.data.token; $script:Paired = $true; break }
  if ($message.event -match 'unauthorized|denied|timeout|error') { throw 'TV has not authorized this keyboard. Accept its remote-control prompt, then reconnect.' }
 }
 if (-not $script:Paired) { throw 'TV authorization timed out.' }
 Set-Status 'Connected. Focus a TV field, type here, then Send text.'
}
function Send-Message($Message) {
 $wire = [System.Text.Encoding]::UTF8.GetBytes(($Message | ConvertTo-Json -Depth 8 -Compress))
 $cancel = [System.Threading.CancellationTokenSource]::new([TimeSpan]::FromSeconds(5))
 try { [void]$script:Socket.SendAsync([ArraySegment[byte]]::new($wire),[System.Net.WebSockets.WebSocketMessageType]::Text,$true,$cancel.Token).GetAwaiter().GetResult() }
 finally { $cancel.Dispose() }
}
function Send-Key([string]$Key) {
 Connect-Keyboard
 Send-Message @{method='ms.remote.control';params=@{Cmd='Click';DataOfCmd=$Key;Option='false';TypeOfRemote='SendRemoteKey'}}
 Set-Status 'Key sent. Check the TV field.'
}
if ($Probe) {
 try { Connect-Keyboard; Write-Output 'KEYBOARD_CONNECTED_NO_TEXT_SENT' }
 finally { if ($script:Socket) { $script:Socket.Dispose() } }
 exit 0
}
$form = [System.Windows.Forms.Form]::new()
$form.Text = 'AU8000 private PC keyboard'
$form.Size = [System.Drawing.Size]::new(660,365)
$form.StartPosition = 'CenterScreen'
$intro = [System.Windows.Forms.Label]::new()
$intro.Text = 'Focus the browser field on the TV, then send text. Nothing is logged.'
$intro.SetBounds(18,15,610,34);$form.Controls.Add($intro)
$textEntry = [System.Windows.Forms.TextBox]::new();$textEntry.SetBounds(18,57,605,30)
$textEntry.UseSystemPasswordChar = $true;$textEntry.MaxLength = 1500;$form.Controls.Add($textEntry)
$hide = [System.Windows.Forms.CheckBox]::new();$hide.Text = 'Hide typed text';$hide.Checked=$true
$hide.SetBounds(18,95,170,25);$hide.Add_CheckedChanged({$textEntry.UseSystemPasswordChar=$hide.Checked});$form.Controls.Add($hide)
function Add-Button([string]$Text,[int]$X,[int]$Y,[int]$Width,[scriptblock]$Action) {
 $button=[System.Windows.Forms.Button]::new();$button.Text=$Text;$button.SetBounds($X,$Y,$Width,34)
 $button.Add_Click($Action);$form.Controls.Add($button)
}
Add-Button 'Connect' 18 130 105 {try {$script:Paired=$false;Connect-Keyboard} catch {Set-Status 'Connection failed. Check TV authorization; reconnect to retry.'}}
Add-Button 'Send text' 135 130 120 {
 try {
  if (-not $textEntry.Text.Length) {Set-Status 'Type text first.';return}
  Connect-Keyboard
  $encoded=[Convert]::ToBase64String([System.Text.Encoding]::UTF8.GetBytes($textEntry.Text))
  if ($method.SelectedIndex -eq 0) {
   if (-not $script:PairToken) {Set-Status 'TV supplied no IME token. Select Paced WebSocket explicitly to try that method.';return}
   $http=[AuTvSocket]::CreateHttp([AuTvSocket]::SeenFingerprint)
   try {
    $target='https://'+$Tv+':8002/api/v2/remoteControl/imeInput/'+[Uri]::EscapeDataString($encoded)+'?token='+[Uri]::EscapeDataString($script:PairToken)
    $reply=$http.PostAsync($target,[System.Net.Http.ByteArrayContent]::new([byte[]]::new(0))).GetAwaiter().GetResult()
    try { if (-not $reply.IsSuccessStatusCode) {Set-Status ('TV IME rejected request (HTTP '+[int]$reply.StatusCode+'). No text was retried.');return} }
    finally {$reply.Dispose()}
   } finally {$http.Dispose();$target=$null}
  } else {
   Send-Message @{method='ms.channel.emit';params=@{event='custom.remote.textReceived';to='broadcast'}}
   Start-Sleep -Milliseconds 600
   Send-Message @{method='ms.remote.control';params=@{Cmd=$encoded;DataOfCmd='base64';TypeOfRemote='SendInputString'}}
   Start-Sleep -Milliseconds 600
   # Keep the TV field active; closing IME immediately can discard pending text.
  }
  $textEntry.Clear();$encoded=$null;Set-Status 'Request sent; check the TV. Field delivery is unconfirmed. Enter was not pressed.' 
 } catch {Set-Status 'Send failed; text was not retried. Check the TV field before resending.'}
}
Add-Button 'Enter' 267 130 100 {try {Send-Key 'KEY_ENTER'} catch {Set-Status 'Key failed. Reconnect.'}}
Add-Button 'Back' 379 130 100 {try {Send-Key 'KEY_RETURN'} catch {Set-Status 'Key failed. Reconnect.'}}
Add-Button 'Clear local' 491 130 132 {$textEntry.Clear();Set-Status 'Local text cleared.'}
Add-Button 'Left' 18 175 105 {try {Send-Key 'KEY_LEFT'} catch {Set-Status 'Key failed.'}}
Add-Button 'Right' 135 175 120 {try {Send-Key 'KEY_RIGHT'} catch {Set-Status 'Key failed.'}}
Add-Button 'Up' 267 175 100 {try {Send-Key 'KEY_UP'} catch {Set-Status 'Key failed.'}}
Add-Button 'Down' 379 175 100 {try {Send-Key 'KEY_DOWN'} catch {Set-Status 'Key failed.'}}
$method=[System.Windows.Forms.ComboBox]::new();$method.DropDownStyle='DropDownList';$method.SetBounds(18,220,605,30)
[void]$method.Items.Add('HTTPS IME (including password fields)')
[void]$method.Items.Add('Paced WebSocket (ordinary text fields)')
$method.SelectedIndex=0;$form.Controls.Add($method)
$script:StatusLabel=[System.Windows.Forms.Label]::new();$script:StatusLabel.SetBounds(18,270,610,50)
$script:StatusLabel.Text='Not connected. Click Connect; accept the TV prompt if shown.';$form.Controls.Add($script:StatusLabel)
$form.Add_FormClosed({$textEntry.Clear();$script:PairToken=$null;if($script:Socket){$script:Socket.Dispose()}})
$form.Add_Shown({[Console]::WriteLine('KEYBOARD_WINDOW_SHOWN_VERSION_2')})
[System.Windows.Forms.Application]::Run($form)
