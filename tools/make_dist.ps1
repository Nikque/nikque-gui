param(
	# the ZIPs of the engines as they are attached to their releases (not the bin\ of a worktree: the eval.dat in git is
	# not the one of every release; newedax.13 needs the eval.dat of its own ZIP)
	[Parameter(Mandatory)] [string]$NikqueZip,    # edax-4.5.5-nikque.<n>.zip
	[Parameter(Mandatory)] [string]$NewedaxZip,   # edax-4.5.5-newedax.<n>-64.zip
	# values from tools\engines.json by default (override only when explicitly passed)
	[string]$EnginesJson = "",
	[string]$NikqueName = "",
	[string]$NikqueSha = "",
	[long]$NikqueSize = 0,
	[string]$NikqueCommit = "",
	[long]$NikqueEvalSize = 0,
	[string]$NewedaxName = "",
	[string]$NewedaxSha = "",
	[long]$NewedaxSize = 0,
	[string]$NewedaxCommit = "",
	[long]$NewedaxEvalSize = 0,
	[long]$NewedaxTiltSize = 0,
	[long]$NewedaxNnSize = 0,
	[long]$NewedaxNnloSize = 0,
	[long]$NewedaxMpcSize = 0,
	[string]$Out = "D:\nikque-gui\dist",
	[string]$Eng = ""   # the new empty folder the ZIPs are unpacked in (default: $Out\engines-<version>)
)
# Makes the distribution of nikque GUI: a folder nikque-gui-<version> and its ZIP in $Out.
#   nikque-gui.exe, config.ini (res\default-config.ini), readme.txt, LICENSE.txt, lang\*.txt, manual\ (ja, en, images)
#   engines\nikque and engines\newedax: wEdax-x86-64-v4.exe, -v3.exe, wEdax-x86-64.exe (exe=auto chooses among them),
#   data\eval.dat, LICENSE.txt (GPL v3 of the engine) and SOURCE.txt (where the source is).
#   engines\newedax also has the files Heath reads next to eval.dat: data\eval.dat.tilt, .nn, .nnlo and .mpc.
# The engines come from the ZIPs of their releases: the SHA-256 and the size of each ZIP are checked against the values
# of its release. The three x64 executables, the eval files in bin\data and LICENSE are extracted to a new folder.
# The sizes of the eval files and the SHA-256 of each copied file are checked.
# The GUI is taken from build\Release (build.cmd): the measuring build (NG_MEASURE) is refused.
#   opening.ini (res\opening.ini: the names of the openings, without note lines).
# The texts of the GUI (.txt, .ini, .md outside engines\) are written with CRLF, as in the releases before.
# No book, no test files. A list of the files with their SHA-256 is written next to the ZIP.
# Nothing made before is overwritten: the script stops if the folder, the ZIP or $Eng is there.
$ErrorActionPreference = "Stop"
Add-Type -AssemblyName System.IO.Compression.FileSystem
$root = Split-Path -Parent $PSScriptRoot
if (-not $EnginesJson) { $EnginesJson = Join-Path $PSScriptRoot "engines.json" }
if (-not (Test-Path $EnginesJson)) { throw "$EnginesJson not found" }
$engCfg = Get-Content -Raw -Encoding UTF8 $EnginesJson | ConvertFrom-Json
if (-not $NikqueName) { $NikqueName = [string]$engCfg.nikque.tag }
if (-not $NikqueSha) { $NikqueSha = [string]$engCfg.nikque.zip_sha256 }
if ($NikqueSize -le 0 -and $null -ne $engCfg.nikque.zip_size) { $NikqueSize = [long]$engCfg.nikque.zip_size }
if (-not $NikqueCommit) { $NikqueCommit = [string]$engCfg.nikque.commit }
if ($NikqueEvalSize -le 0 -and $null -ne $engCfg.nikque.eval.'eval.dat'.size) { $NikqueEvalSize = [long]$engCfg.nikque.eval.'eval.dat'.size }
if (-not $NewedaxName) { $NewedaxName = [string]$engCfg.newedax.tag }
if (-not $NewedaxSha) { $NewedaxSha = [string]$engCfg.newedax.zip_sha256 }
if ($NewedaxSize -le 0 -and $null -ne $engCfg.newedax.zip_size) { $NewedaxSize = [long]$engCfg.newedax.zip_size }
if (-not $NewedaxCommit) { $NewedaxCommit = [string]$engCfg.newedax.commit }
if ($NewedaxEvalSize -le 0 -and $null -ne $engCfg.newedax.eval.'eval.dat'.size) { $NewedaxEvalSize = [long]$engCfg.newedax.eval.'eval.dat'.size }
if ($NewedaxTiltSize -le 0 -and $null -ne $engCfg.newedax.eval.'eval.dat.tilt'.size) { $NewedaxTiltSize = [long]$engCfg.newedax.eval.'eval.dat.tilt'.size }
if ($NewedaxNnSize -le 0 -and $null -ne $engCfg.newedax.eval.'eval.dat.nn'.size) { $NewedaxNnSize = [long]$engCfg.newedax.eval.'eval.dat.nn'.size }
if ($NewedaxNnloSize -le 0 -and $null -ne $engCfg.newedax.eval.'eval.dat.nnlo'.size) { $NewedaxNnloSize = [long]$engCfg.newedax.eval.'eval.dat.nnlo'.size }
if ($NewedaxMpcSize -le 0 -and $null -ne $engCfg.newedax.eval.'eval.dat.mpc'.size) { $NewedaxMpcSize = [long]$engCfg.newedax.eval.'eval.dat.mpc'.size }
$missing = @()
if (-not $NikqueName) { $missing += "nikque.tag" }
if (-not $NikqueSha) { $missing += "nikque.zip_sha256" }
if ($NikqueSize -le 0) { $missing += "nikque.zip_size" }
if (-not $NikqueCommit) { $missing += "nikque.commit" }
if ($NikqueEvalSize -le 0) { $missing += "nikque.eval.eval.dat.size" }
if (-not $NewedaxName) { $missing += "newedax.tag" }
if (-not $NewedaxSha) { $missing += "newedax.zip_sha256" }
if ($NewedaxSize -le 0) { $missing += "newedax.zip_size" }
if (-not $NewedaxCommit) { $missing += "newedax.commit" }
if ($NewedaxEvalSize -le 0) { $missing += "newedax.eval.eval.dat.size" }
if ($NewedaxTiltSize -le 0) { $missing += "newedax.eval.eval.dat.tilt.size" }
if ($NewedaxNnSize -le 0) { $missing += "newedax.eval.eval.dat.nn.size" }
if ($NewedaxNnloSize -le 0) { $missing += "newedax.eval.eval.dat.nnlo.size" }
if ($NewedaxMpcSize -le 0) { $missing += "newedax.eval.eval.dat.mpc.size" }
if ($missing.Count -gt 0) {
	throw "$EnginesJson にエンジンの確定値がまだ入っていません（未設定: $($missing -join ', ')）。ビルド後に tools\update_engines.py で入れてください。"
}
$NikqueRepoUrl = "https://github.com/" + [string]$engCfg.nikque.repo
$NewedaxRepoUrl = "https://github.com/" + [string]$engCfg.newedax.repo
$cml = Get-Content -Raw (Join-Path $root "CMakeLists.txt")
if ($cml -notmatch "project\(nikque_gui VERSION ([0-9.]+)") { throw "no version in CMakeLists.txt" }
$ver = $Matches[1]
$cache = Get-Content -Raw (Join-Path $root "build\CMakeCache.txt")
if ($cache -notmatch "(?m)^NG_MEASURE:BOOL=OFF") { throw "build\ is not the default build (NG_MEASURE is on)" }
$gui = Join-Path $root "build\Release\nikque-gui.exe"
if (-not (Test-Path $gui)) { throw "build\Release\nikque-gui.exe is not built" }
if ((Get-Item $gui).VersionInfo.ProductVersion -ne $ver) { throw "nikque-gui.exe is not $ver (build it again)" }
# the version of the manifest is the one of the product (res\app.rc), with four numbers (0.42: 0.42.0.0)
$man = Get-Content -Raw (Join-Path $root "res\app.manifest")
$ver4 = (@($ver.Split(".")) + "0", "0", "0")[0..3] -join "."
if ($man -notmatch ('name="Nikque\.nikque-gui" version="' + [regex]::Escape($ver4) + '"')) { throw "res\app.manifest is not version $ver4" }
# the files of the GUI as committed (no changes not committed), and the program built after its last commit
$dirty = & git --no-optional-locks -C $root status --porcelain --untracked-files=no
if ($LASTEXITCODE -ne 0) { throw "git status failed in $root" }
$extra = & git --no-optional-locks -C $root ls-files --others -- lang manual
if ($LASTEXITCODE -ne 0) { throw "git ls-files failed in $root" }
if ($extra) { throw "untracked files in the GUI distribution inputs:`n$($extra -join "`n")" }
if ($dirty) { throw "the files of the GUI have changes not committed:`n$($dirty -join "`n")" }
$committed = [DateTimeOffset]::FromUnixTimeSeconds([long](& git --no-optional-locks -C $root log -1 --format=%ct)).LocalDateTime
if ((Get-Item $gui).LastWriteTime -lt $committed) { throw "nikque-gui.exe is older than the last commit (build it again)" }

$name = "nikque-gui-$ver"
$dst = Join-Path $Out $name
$zip = Join-Path $Out "$name.zip"
if (-not $Eng) { $Eng = Join-Path $Out "engines-$ver" }
foreach ($p in $dst, $zip, $Eng) { if (Test-Path $p) { throw "$p is there (made before: not overwritten)" } }
$Engines = [ordered]@{
	nikque  = @{ Zip = $NikqueZip; Sha = $NikqueSha; Size = $NikqueSize
		EvalFiles = [ordered]@{ "eval.dat" = $NikqueEvalSize }
		Title = "Edax (C version, nikque)"; Repo = $NikqueRepoUrl; Tag = $NikqueName; Commit = $NikqueCommit }
	newedax = @{ Zip = $NewedaxZip; Sha = $NewedaxSha; Size = $NewedaxSize
		EvalFiles = [ordered]@{ "eval.dat" = $NewedaxEvalSize; "eval.dat.tilt" = $NewedaxTiltSize; "eval.dat.nn" = $NewedaxNnSize
			"eval.dat.nnlo" = $NewedaxNnloSize; "eval.dat.mpc" = $NewedaxMpcSize }
		Title = "Heath (formerly newedax, C++ version of Edax)"; Repo = $NewedaxRepoUrl; Tag = $NewedaxName; Commit = $NewedaxCommit }
}
$engineFiles = @(
	@("bin/wEdax-x86-64-v4.exe", "wEdax-x86-64-v4.exe"),
	@("bin/wEdax-x86-64-v3.exe", "wEdax-x86-64-v3.exe"),
	@("bin/wEdax-x86-64.exe", "wEdax-x86-64.exe"),
	@("LICENSE", "LICENSE.txt")
)
# the files of each engine: those above and its eval files (all needed: a missing one stops the script)
foreach ($en in $Engines.Values) { $en.Files = $engineFiles + @(foreach ($f in $en.EvalFiles.Keys) { , @("bin/data/$f", "data\$f") }) }

# the ZIPs of the engines: SHA-256 and size, then unpacked
New-Item -ItemType Directory -Force $Out | Out-Null
New-Item -ItemType Directory $Eng | Out-Null
foreach ($k in $Engines.Keys) {
	$en = $Engines[$k]
	$z = Get-Item $en.Zip
	# the ZIP is of the version named (edax-4.5.5-heath.26.2-64.zip for v4.5.5-heath.26.2): the values below are of that release
	$ver = $en.Tag -replace '^v', ''
	if ($z.Name -notmatch ('^edax-' + [regex]::Escape($ver) + '(?:-\d+)?\.zip$')) { throw "$($z.Name) is not the ZIP of $($en.Tag) (give -${k}Name and the values of its release)" }
	$h = (Get-FileHash -Algorithm SHA256 $z.FullName).Hash.ToLower()
	if ($h -ne $en.Sha.ToLower() -or $z.Length -ne $en.Size) { throw "$($z.Name): SHA-256 $h, $($z.Length) bytes (not the values of the release)" }
	"zip ok  $h  $($z.Length)  $($z.Name)"
	$dir = Join-Path $Eng $k
	New-Item -ItemType Directory $dir | Out-Null
	$archive = [IO.Compression.ZipFile]::OpenRead($z.FullName)
	try {
		foreach ($p in $en.Files) {
			$entry = $archive.GetEntry($p[0])
			if (-not $entry) { throw "$($z.Name) is missing $($p[0])" }
			$target = Join-Path $dir $p[0]
			[IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($target)) | Out-Null
			[IO.Compression.ZipFileExtensions]::ExtractToFile($entry, $target)
		}
	} finally { $archive.Dispose() }
	foreach ($f in $en.EvalFiles.Keys) {
		$ev = Get-Item (Join-Path $dir "bin\data\$f")
		if ($ev.Length -ne $en.EvalFiles[$f]) { throw "$k\bin\data\${f}: $($ev.Length) bytes, not $($en.EvalFiles[$f]) (not the eval file of this release)" }
	}
	$en.Tree = $dir
}

New-Item -ItemType Directory -Force (Join-Path $dst "lang") | Out-Null
Copy-Item $gui $dst
Copy-Item (Join-Path $root "readme.txt") $dst
Copy-Item (Join-Path $root "LICENSE.txt") $dst
Copy-Item (Join-Path $root "res\default-config.ini") (Join-Path $dst "config.ini")
Copy-Item (Join-Path $root "res\opening.ini") (Join-Path $dst "opening.ini")
Copy-Item (Join-Path $root "lang\*.txt") (Join-Path $dst "lang")
Copy-Item -Recurse (Join-Path $root "manual") $dst
# the texts of the GUI with CRLF, whatever the line ends of the worktree are (as the releases before)
$texts = @(Get-ChildItem -Recurse -File $dst | Where-Object { $_.Extension -in ".txt", ".ini", ".md" })
foreach ($t in $texts) {
	$b = [System.IO.File]::ReadAllBytes($t.FullName)
	$s = [System.Text.Encoding]::Latin1.GetString($b).Replace("`r`n", "`n").Replace("`n", "`r`n")   # (bytes kept: UTF-8 as it is)
	[System.IO.File]::WriteAllBytes($t.FullName, [System.Text.Encoding]::Latin1.GetBytes($s))
}

function Copy-Engine([string]$folder) {
	$x = $Engines[$folder]
	$tree = $x.Tree
	$edir = Join-Path $dst "engines\$folder"
	New-Item -ItemType Directory -Force (Join-Path $edir "data") | Out-Null
	foreach ($p in $x.Files) { Copy-Item (Join-Path $tree $p[0]) (Join-Path $edir $p[1]) }
	$text = @(
		"$($x.Title) $($x.Tag)"
		""
		"This engine is free software under the GNU General Public License version 3 (LICENSE.txt)."
		"It runs as a separate program; nikque GUI (MIT License) starts it and talks to it with text commands."
		"このエンジンは GNU GPL v3（LICENSE.txt）の自由なソフトウェアです。別のプログラムとして動き、"
		"nikque GUI（MIT）が起動して文字の命令でやりとりします。"
		""
		"Source / ソース: $($x.Repo)"
		"Tag / タグ: $($x.Tag)"
		"Commit: $($x.Commit)"
		"ZIP: $(Split-Path -Leaf $x.Zip)"
		"ZIP SHA-256: $($x.Sha)"
		"Files / ファイル: wEdax-x86-64-v4.exe (AVX-512), wEdax-x86-64-v3.exe (AVX2), wEdax-x86-64.exe (other x64 CPUs), $(@($x.EvalFiles.Keys | ForEach-Object { "data\$_" }) -join ", ")"
	)
	[System.IO.File]::WriteAllText((Join-Path $edir "SOURCE.txt"), ($text -join "`r`n") + "`r`n", (New-Object System.Text.UTF8Encoding($false)))
	# the copies are the bytes unpacked from the ZIP
	foreach ($p in $x.Files) {
		$a = (Get-FileHash -Algorithm SHA256 (Join-Path $tree $p[0])).Hash
		$b = (Get-FileHash -Algorithm SHA256 (Join-Path $edir $p[1])).Hash
		if ($a -ne $b) { throw "$folder\$($p[1]) differs from the zip" }
	}
}
foreach ($k in $Engines.Keys) { Copy-Engine $k }

# checks: nothing for tests or measuring, no folder of the build machine in the GUI
$bad = Get-ChildItem -Recurse $dst | Where-Object { $_.Name -match '^(book\.dat|kept\.txt|config-test.*|.*\.pdb|.*\.log|measure.*)$' -or $_.FullName.Substring($dst.Length) -match '\\_test\\' -or ($_.Name -eq "opening.ini" -and $_.DirectoryName -ne $dst) }
if ($bad) { throw "files that must not be in the distribution: $($bad.FullName -join ', ')" }
# the only .dat files (and .dat.<name>): the eval files of the two engines, all of them
$dat = @(Get-ChildItem -Recurse -File $dst | Where-Object { $_.Name -match '\.dat(\.|$)' } | ForEach-Object { $_.FullName.Substring($dst.Length + 1) })
$want = @(foreach ($k in $Engines.Keys) { foreach ($f in $Engines[$k].EvalFiles.Keys) { "engines\$k\data\$f" } })
if (Compare-Object $want $dat) { throw ".dat files: $($dat -join ', ') (wanted: $($want -join ', '))" }
# the texts of the GUI: CRLF only (no line ending with LF alone)
foreach ($t in $texts) {
	$s = [System.Text.Encoding]::Latin1.GetString([System.IO.File]::ReadAllBytes($t.FullName))
	if ($s -match "(?<!`r)`n") { throw "$($t.FullName) has a line ending with LF alone" }
}
# the opening names: res\opening.ini only, without the note lines ("//")
if (Select-String -Path (Join-Path $dst "opening.ini") -Pattern '^[\s　]*//' -Quiet) { throw "opening.ini holds note lines" }
$bytes = [System.IO.File]::ReadAllBytes($gui)
$ascii = [System.Text.Encoding]::ASCII.GetString($bytes)
$wide = [System.Text.Encoding]::Unicode.GetString($bytes)
foreach ($w in "measure-trace", "NG_MEASURE", "nikque-gui\build", "nikque-gui\src", "_test", "edaxwork") {
	if ($ascii.IndexOf($w, [StringComparison]::OrdinalIgnoreCase) -ge 0 -or $wide.IndexOf($w, [StringComparison]::OrdinalIgnoreCase) -ge 0) { throw "nikque-gui.exe holds '$w'" }
}
"checks ok: .dat = $($dat -join ', ')"

Compress-Archive -Path $dst -DestinationPath $zip -CompressionLevel Optimal
$list = Join-Path $Out "$name-files.txt"
$lines = @("$name  (" + (Get-Date -Format "yyyy-MM-dd HH:mm") + ")", "")
foreach ($f in Get-ChildItem -Recurse -File $dst | Sort-Object FullName) {
	$rel = $f.FullName.Substring($dst.Length + 1)
	$lines += "{0}  {1,12:N0}  {2}" -f (Get-FileHash -Algorithm SHA256 $f.FullName).Hash.ToLower(), $f.Length, $rel
}
$z = Get-Item $zip
$lines += "", ("{0}  {1,12:N0}  {2}" -f (Get-FileHash -Algorithm SHA256 $zip).Hash.ToLower(), $z.Length, $z.Name)
[System.IO.File]::WriteAllText($list, ($lines -join "`r`n") + "`r`n", (New-Object System.Text.UTF8Encoding($false)))
$lines
