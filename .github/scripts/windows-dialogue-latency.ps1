$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $true
$results = New-Item -ItemType Directory -Force windows-latency-results
$fontDirectory = Join-Path $results.FullName 'fonts'
python .github/scripts/fetch-dialogue-fonts.py $fontDirectory |
    Set-Content (Join-Path $results.FullName 'font-sha256.txt')
$fonts = @('NotoSans-Regular.ttf', 'NotoSansCJKjp-Regular.otf', 'NotoSansMyanmar-Regular.ttf') |
    ForEach-Object { Join-Path $fontDirectory $_ }

$prefix = Join-Path $env:VCPKG_ROOT "installed/$env:VCPKG_DEFAULT_TRIPLET"
$env:PKG_CONFIG = Join-Path $prefix 'tools/pkgconf/pkgconf.exe'
$env:PKG_CONFIG_PATH = "$prefix/lib/pkgconfig;$prefix/share/pkgconfig"
$env:PKG_CONFIG_LIBDIR = $env:PKG_CONFIG_PATH
$release = meson introspect --buildoptions $env:BUILD_DIR | ConvertFrom-Json
$cArgs = ($release | Where-Object name -eq 'c_args').value -join ' '
$linkArgs = ($release | Where-Object name -eq 'c_link_args').value -join ' '
$configurations = @(
    @{ Label = 'Original debugoptimized'; Build = 'build-dll-original'; Type = 'debugoptimized'; Assert = 'false' },
    @{ Label = 'Original release with assertions'; Build = 'build-dll-assert'; Type = 'release'; Assert = 'false' },
    @{ Label = 'Original release'; Build = 'build-dll-release'; Type = 'release'; Assert = 'true' },
    @{ Label = 'Optimized release'; Build = $env:BUILD_DIR }
)
foreach ($config in $configurations) {
    if ($config.Type) {
        meson setup $config.Build latency-baseline "--buildtype=$($config.Type)" `
            "-Db_ndebug=$($config.Assert)" -Ddebug=true -Ddefault_library=shared -Db_vscrt=mt `
            -Dfontconfig=disabled -Dtest=disabled -Dcompare=disabled -Dprofile=disabled `
            -Dfuzz=disabled -Dcheckasm=disabled "-Dc_args=$cArgs" "-Dc_link_args=$linkArgs"
        meson compile -C $config.Build
    }
    $binaryDirectory = Join-Path (Join-Path $PWD $config.Build) 'libass'
    $importLibrary = Get-ChildItem $binaryDirectory -File -Filter *.lib |
        Where-Object { $_.Name -match '^(lib)?ass([.-][^.]+)?\.lib$' } |
        Select-Object -First 1
    if (!$importLibrary) { throw "Missing DLL import library in $binaryDirectory" }
    $dll = Get-ChildItem $binaryDirectory -File -Filter 'ass*.dll' | Select-Object -First 1
    if (!$dll) { throw "Missing DLL in $binaryDirectory" }
    $binary = [Text.Encoding]::ASCII.GetString([IO.File]::ReadAllBytes($dll.FullName))
    $hasRegistry = $binary.Contains('Invalid RGBA aligned free/ownership operation:')
    if ($hasRegistry -ne ($config.Assert -eq 'false')) {
        throw "Unexpected debug registry presence in $($config.Label)"
    }
    Write-Host "$($config.Label), RGBA debug registry present: $hasRegistry"
    $source = if ($config.Type) { 'latency-baseline/libass' } else { 'libass' }
    $config.Exe = Join-Path $binaryDirectory 'dialogue-latency.exe'
    $obj = Join-Path $binaryDirectory 'dialogue-latency.obj'
    cl.exe /nologo /O2 /utf-8 /std:c11 /DMANGETSU "/I$source" test/dialogue_latency.c `
        $importLibrary.FullName "/Fo$obj" "/Fe$($config.Exe)"
    meson introspect --buildoptions $config.Build |
        Set-Content (Join-Path $results.FullName "$($config.Build)-options.json")
}

function Median([double[]] $values) {
    $sorted = $values | Sort-Object
    $sorted[1]
}

$samples = @{}
for ($round = 0; $round -lt 3; $round++) {
    for ($offset = 0; $offset -lt $configurations.Count; $offset++) {
        $config = $configurations[($offset + $round) % $configurations.Count]
        $exe = $config.Exe
        foreach ($api in @('legacy', 'rgba')) {
            $file = Join-Path $results.FullName "$($config.Build).$api.$round.csv"
            & $exe timing $api @fonts | Set-Content $file
            foreach ($row in Import-Csv $file) {
                $key = "$($config.Label)|$api|$($row.height)|$($row.workload)"
                $samples[$key] += @($row)
            }
        }
    }
}
$summary = @(
    '## Windows DLL dialogue benchmark',
    '',
    'Median of three runs, in milliseconds. CPU cycle counts are in the CSV files.',
    '',
    '| Case | Height | API | Build | Median | P95 | P99 | Saved ms vs original debugoptimized | Saved % |',
    '|---|---:|---|---|---:|---:|---:|---:|---:|'
)
foreach ($key in $samples.Keys | Sort-Object) {
    $label, $api, $height, $case = $key -split '\|'
    $sample = $samples[$key]
    $median = Median $sample.median_us
    $p95 = Median $sample.p95_us
    $p99 = Median $sample.p99_us
    $reference = Median $samples["Original debugoptimized|$api|$height|$case"].median_us
    $summary += ('| {0} | {1} | {2} | {3} | {4:F4} | {5:F4} | {6:F4} | {7:F4} | {8:F1}% |' -f
        $case, $height, $api, $label, ($median / 1000), ($p95 / 1000), ($p99 / 1000),
        (($reference - $median) / 1000), (100 * ($reference - $median) / $reference))
}
$summary | Set-Content (Join-Path $results.FullName 'report.md')
$summary >> $env:GITHUB_STEP_SUMMARY
