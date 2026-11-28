# Niezalezne wyprowadzenie kluczy SRTP z KMI Rusta (AES-256 CM PRF).
$kmi = [System.IO.File]::ReadAllBytes('kobuz_debug\rust_kmi.bin')
$masterKey = [byte[]]$kmi[32..63]
$masterSalt = [byte[]]$kmi[76..87]
$hex = { param([byte[]]$b) ($b | ForEach-Object { $_.ToString('x2') }) -join '' }
Write-Host "master_key  $(& $hex $masterKey)"
Write-Host "master_salt $(& $hex $masterSalt)"

function Encrypt-Block([byte[]]$Key, [byte[]]$Block) {
    $aes = [System.Security.Cryptography.Aes]::Create()
    $aes.Key = $Key
    $aes.Mode = [System.Security.Cryptography.CipherMode]::ECB
    $aes.Padding = [System.Security.Cryptography.PaddingMode]::None
    $transform = $aes.CreateEncryptor()
    $result = $transform.TransformFinalBlock($Block, 0, $Block.Length)
    $transform.Dispose(); $aes.Dispose()
    return [byte[]]$result
}

function Derive([int]$Label, [int]$Length) {
    $salt = [byte[]]$masterSalt.Clone()
    $salt[7] = [byte]($salt[7] -bxor $Label)
    $out = New-Object 'System.Collections.Generic.List[byte]'
    $round = 0
    while ($out.Count -lt $Length) {
        $block = New-Object byte[] 16
        [Array]::Copy($salt, 0, $block, 0, 12)
        $block[14] = [byte]($round -shr 8)
        $block[15] = [byte]($round -band 0xff)
        $encrypted = Encrypt-Block $masterKey $block
        $take = [Math]::Min(16, $Length - $out.Count)
        $out.AddRange([byte[]]($encrypted[0..($take - 1)]))
        $round++
    }
    return [byte[]]($out.ToArray())
}

$key = Derive 0 32
$salt = Derive 2 12
$probe = [System.IO.File]::ReadAllBytes('kobuz_debug\probe_gcm_key.bin')
$keyHex = & $hex $key
$saltHex = & $hex $salt
$probeKeyHex = & $hex ([byte[]]$probe[0..31])
$probeSaltHex = & $hex ([byte[]]$probe[32..43])
Write-Host "session_key  $keyHex"
Write-Host "session_salt $saltHex"
Write-Host "kobuz_key    $probeKeyHex"
Write-Host "kobuz_salt   $probeSaltHex"
Write-Host "ZGODNE: $(($keyHex -eq $probeKeyHex) -and ($saltHex -eq $probeSaltHex))"
