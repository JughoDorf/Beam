param(
    [Parameter(Mandatory)] [string] $Archive,
    [Parameter(Mandatory)] [string] $RecoveryKey,
    [Parameter(Mandatory)] [string] $Destination
)

$ErrorActionPreference = 'Stop'
if ($PSVersionTable.PSVersion.Major -lt 7) { throw 'Use PowerShell 7 or later.' }
$header = [Text.Encoding]::ASCII.GetBytes("BEAM-RECOVERY-AES256-GCM-v1")
$key = [Convert]::FromBase64String((Get-Content -LiteralPath $RecoveryKey -Raw).Trim())
$data = [IO.File]::ReadAllBytes((Resolve-Path -LiteralPath $Archive).Path)
if ($key.Length -ne 32 -or $data.Length -lt ($header.Length + 28) -or
    -not [Linq.Enumerable]::SequenceEqual([byte[]]$data[0..($header.Length-1)], $header)) {
    throw 'Invalid Beam recovery archive or key.'
}
$offset = $header.Length
$nonce = [byte[]]$data[$offset..($offset+11)]
$tag = [byte[]]$data[($offset+12)..($offset+27)]
$ciphertext = [byte[]]$data[($offset+28)..($data.Length-1)]
$plaintext = [byte[]]::new($ciphertext.Length)
$aes = [Security.Cryptography.AesGcm]::new($key, 16)
try {
    $aes.Decrypt($nonce, $ciphertext, $tag, $plaintext, $header)
    if (Test-Path -LiteralPath $Destination) { throw 'Choose a new, empty destination.' }
    $folder = (New-Item -ItemType Directory -Path $Destination).FullName
    $stream = [IO.MemoryStream]::new($plaintext, $false)
    try {
        $zip = [IO.Compression.ZipArchive]::new($stream, [IO.Compression.ZipArchiveMode]::Read)
        try {
            [IO.Compression.ZipFileExtensions]::ExtractToDirectory($zip, $folder, $false)
        } finally { $zip.Dispose() }
    } finally { $stream.Dispose() }
    Write-Output "Restored confidential files to: $folder"
} finally {
    $aes.Dispose()
    [Array]::Clear($plaintext)
    [Array]::Clear($key)
}
