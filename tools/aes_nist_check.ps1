$k = [byte[]](0..31)
$p = [byte[]](0,17,34,51,68,85,102,119,136,153,170,187,204,221,238,255)
$a = [System.Security.Cryptography.Aes]::Create()
$a.Key = $k
$a.Mode = [System.Security.Cryptography.CipherMode]::ECB
$a.Padding = [System.Security.Cryptography.PaddingMode]::None
$t = $a.CreateEncryptor()
$c = $t.TransformFinalBlock($p, 0, 16)
Write-Host (($c | ForEach-Object { $_.ToString('x2') }) -join '')
Write-Host 'oczekiwane: 8ea2b7ca516745bfeafc49904b496089'
