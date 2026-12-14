$ErrorActionPreference = 'Stop'

$projectRoot = Split-Path -Parent $PSScriptRoot
$fontPath = $env:TAB5_FONT_PATH
if ([string]::IsNullOrWhiteSpace($fontPath)) {
    $fontPath = Join-Path $env:WINDIR 'Fonts\NotoSansSC-VF.ttf'
}
if (-not (Test-Path -LiteralPath $fontPath)) {
    throw "Noto Sans SC font not found at '$fontPath'. Set TAB5_FONT_PATH to the font file."
}

$symbols = '中文横屏验证默认界面语言简体显示与字形已启用上板测试语音助手小智音乐播放图片浏览设备控制返回设置暂停当前连接准备中点按欢迎使用，。！？：·×→卡片进入触控待测收到等待硬件诊断音频存储成功失败请插入未挂载网络验证控制协议模块开发路径状态运行就绪定扫描到个任务启动开始'

# Include every CJK character used by the current application source. This
# keeps runtime status messages and newly added page labels in the generated
# subset without embedding a full CJK font in the firmware.
$cjkCodePoints = [System.Collections.Generic.SortedSet[int]]::new()
$mainDirectory = Join-Path $projectRoot 'main'
$fontDirectory = Join-Path $mainDirectory 'fonts'
$sourceFiles = Get-ChildItem -LiteralPath $mainDirectory -Recurse -File |
    Where-Object {
        ($_.Extension -in @('.c', '.h')) -and
        -not $_.FullName.StartsWith(
            "$fontDirectory\",
            [System.StringComparison]::OrdinalIgnoreCase
        )
    }
foreach ($sourceFile in $sourceFiles) {
    $sourceText = [System.IO.File]::ReadAllText($sourceFile.FullName)
    foreach ($match in [System.Text.RegularExpressions.Regex]::Matches(
        $sourceText,
        '[\u3000-\u303F\u3400-\u4DBF\u4E00-\u9FFF\uFF00-\uFFEF]'
    )) {
        [void]$cjkCodePoints.Add([int][char]$match.Value[0])
    }
}
$symbols += -join @($cjkCodePoints | ForEach-Object { [char]$_ })

$fontHeader = @'
/*
 * UI font subset derived from Noto Sans SC.
 * Copyright 2014-2021 Adobe. See OFL.txt for the SIL Open Font License 1.1.
 * Generated with lv_font_conv 1.5.3; modified font names: tab5_ui_zh_28 and tab5_ui_zh_22.
 */
'@

$fontSpecs = @(
    @{ Size = 28; Name = 'tab5_ui_zh_28' },
    @{ Size = 22; Name = 'tab5_ui_zh_22' }
)
$commonFontArgs = @(
    '--yes', 'lv_font_conv@1.5.3',
    '--font', $fontPath,
    '--bpp', '4',
    '--format', 'lvgl',
    '--lv-include', 'lvgl.h',
    '--no-kerning',
    '--no-compress',
    '--range', '0x20-0x7E',
    '--symbols', $symbols
)

Push-Location $projectRoot
try {
    foreach ($fontSpec in $fontSpecs) {
        $outputPath = Join-Path $projectRoot "main\fonts\$($fontSpec.Name).c"
        $fontArgs = $commonFontArgs + @(
            '--size', [string]$fontSpec.Size,
            '--lv-font-name', $fontSpec.Name,
            '--output', $outputPath
        )

        & npx @fontArgs
        if ($LASTEXITCODE -ne 0) {
            throw "lv_font_conv failed for $($fontSpec.Name) (exit $LASTEXITCODE)."
        }

        $generatedFont = [System.IO.File]::ReadAllText($outputPath)
        $generatedFont = [System.Text.RegularExpressions.Regex]::Replace(
            $generatedFont,
            '\A/\*{10,}[\s\S]*?\*/',
            $fontHeader
        )
        [System.IO.File]::WriteAllText(
            $outputPath,
            $generatedFont,
            [System.Text.UTF8Encoding]::new($false)
        )
    }
}
finally {
    Pop-Location
}
