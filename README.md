# DecombUCF for AviSynth+

コーミングの残ったコマを見つけ、きれいなほうのフィールドだけから作り直す AviSynth+ プラグインです。「ちょっとだけ」氏（tyottoenc）のスクリプト関数 [DecombUCF](http://tyottoenc.blog.fc2.com/blog-entry-9.html) v3.13 と、それが使う外部プラグインを 1 つの DLL にまとめ、マルチスレッドで動くようにしました。

`Prefetch` を付けても、途中から再生しても、逆順に読んでも、出力は変わりません。

[English](#english)

## 使い方

[Releases](https://github.com/DeepRegular/DecombUCF/releases) の zip を展開し、`x64/DecombUCF.dll` を `plugins64+` に入れて、これまでどおり呼びます。

```
DecombUCF(th_mode=5)
...
Prefetch(4)
```

**スクリプト側にある `function DecombUCF` は消してください。** 自動読み込みでは残っている関数が優先され、プラグインは使われません。消せないときは `DecombUCF_DecombUCF(th_mode=5)` と DLL 名を付けて呼べば、必ずプラグインが使われます。DLL のファイル名は変えないでください。

引数は名前も順番も既定値も元の関数と同じです。`frame_cache` は受け取りますが何もしません(元の並びを保つために残しています)。

### おもな引数

| 引数 | 既定値 | 内容 |
|---|---|---|
| `fd_thresh` | 128 | フィールドどうしの差がこれ未満のコマは、きれいとみなして何もしない |
| `th_mode` | 0 | 片フィールドにするかどうかの閾値の組。1〜10 はプリセットで、大きいほど慎重になる。0 は `x1`〜`x5`、`y1`〜`y5` で自分で決める |
| `off_t` / `off_b` | 0 | 先のフィールド／後のフィールドを残すときの閾値に足す値 |
| `chroma` | 1 | ノイズを測る面。0: 輝度、1: 色差、2: 両方 |
| `namax_thresh` / `namax_diff` | 82 / 38 | もともとノイズの多いコマ(砂嵐の演出など)とみなす量と、そのときの閾値。`chroma=1` では使わない |
| `nr` | なし | 両フィールドとも汚れているコマにかけるフィルター |
| `nrt1y` / `nrt2y` / `nrt2x` / `nrw` | 28 / 36 / 53.5 / 2 | `nr` をかけるかどうかの閾値 |
| `debug` / `txt_file` | 0 | 1: 判定を表示、2: フィールド差、3: 測っているノイズ、4: 候補のコマをリストに書き出す、5: 4 に加えて JPEG も、6: リストのとおりに処理、7: 処理しながらリストを書き出す |

`nr` には、元と同じく呼び出したいフィルターを文字列で書きます。`nmax` も使えます。

```
DecombUCF(th_mode=5, nr="""dfttest(sigma=nmax/4)""")
```

### 必要なもの

- 64bit の AviSynth+ 3.7.1 以降
- 8bit の YV12 / YV16 / YV24、64x64 以上(YV12 の高さは 4 の倍数)
- `debug=5` を使うときだけ ImageSeq.dll

TDeint・TMM2・nnedi3・TIVTC・VariableBlur・masktools2・FrameCache は、この処理のためには要りません。ほかで使っているなら残してください。同時に読み込んでも衝突しません。

## 先に知っておいてほしいこと

**手元の DecombUCF は、これまで何もしていなかったかもしれません。** 元の関数は TIVTC の `CFieldDiff` の値で処理するコマを選びますが、[公開ソース](https://github.com/pinterf/TIVTC)(pinterf 版)の `CFieldDiff` には、8bit で大きな負の値を返す不具合があります。値が必ず閾値を下回るため、どのコマも「きれい」と判定され、素通しになります。

これはソースを clang でビルドして確かめたもので、配布されている DLL では未確認です。手元の環境は次のスクリプトで分かります。

```
ScriptClip("""Subtitle(String(CFieldDiff(nt=0, chroma=true)))""")
```

負の値が出たら不具合のある版です。その場合、このプラグインに替えると、これまで素通しだったコマが処理されるようになります。プラグインは正しい値を使います。

## 速さ

1440x1080、4 コアの仮想マシン(Wine 上)での実測です。単位は fps で、読み込みの時間を含みます。元の関数は `CFieldDiff` を直した TIVTC で動かしました。

| 素材と設定 | 元の関数 | 1 スレッド | Prefetch(4) |
|---|---|---|---|
| アニメ、`th_mode=5` | 319 | 617 | 1164 |
| ドラマ、`th_mode=5` | 486 | 668 | 1054 |
| 全コマのノイズを測る(`fd_thresh=0`) | 130 | 364 | 955 |
| 全コマを作り直す | 18.4 | 39.6 | 149 |

上の 2 行は、4 スレッドでは素材の読み込みで頭打ちになっています。

## 元の関数との一致

`CFieldDiff` を直した TIVTC で動かした元の関数と全コマを比べ、`chroma`・`th_mode`・各閾値・`nr`・`debug`、パリティ、YV12/YV16/YV24 を変えても 1 ビットも違いませんでした。SSE2 だけ、SSE4.1 までに制限したときも、同じ制限をかけた元の関数と一致します。判定用の計算には SSE2・SSE4.1・AVX・AVX2 の処理があり、CPU に合わせて自動で選びます。

違うのは次の点です。

- **測る面の幅が 4 の倍数でないとき**(既定の `chroma=1` で YV12 なら、映像の幅が 8 の倍数でないとき): VariableBlur が行の外の初期化されていないメモリを読むため、元の結果に再現性がありません。プラグインは端の画素を延ばして計算します。
- `debug=2` の上段の数値: 元は、自分で描いた文字ごと測っています。
- `debug=5` のリスト: 元は同じ行を何度も書き、別のコマの行も混ざります。プラグインは 1 コマ 1 行、コマ順に書きます。

色差の測り方は AviSynth+ の `Invert` に従います。3.7.6 で計算が変わったため、元の関数と同じく、本体の版によって判定がわずかに変わります。

実機の Windows では未確認です。

## ビルド

Linux で `./build-linux-cross.sh`(clang、lld、llvm-ml、cargo-xwin の SDK)を実行します。

## ライセンス

GPL v2 またはそれ以降です(`LICENSE`)。次のソースを取り込み、または書き直して使っています。

- [nnedi3](https://github.com/jpsdr/NNEDI3) — Kevin Stone(tritical)、pinterf、jpsdr
- [TDeint、TIVTC](https://github.com/pinterf/TIVTC)(FieldDiff)— Kevin Stone、pinterf
- TMM2 — OKA Motofumi(元の TMM は Kevin Stone)
- VariableBlur — Tonny Petersen、Kevin Stone

元の `DecombUCF` は「ちょっとだけ」氏が 2015 年に[ブログ](http://tyottoenc.blog.fc2.com/blog-entry-9.html)で公開したスクリプト関数です。このプラグインは、TMM の代わりに TMM2 を使うよう変えた版をもとにしています。

どれも原作者による版ではないので、不具合はこのリポジトリへお知らせください。

# English

An AviSynth+ plugin that finds frames with leftover combing and rebuilds them from whichever field is cleaner. It packs the script function [DecombUCF](http://tyottoenc.blog.fc2.com/blog-entry-9.html) v3.13 by tyottoenc and the external plugins it uses (nnedi3, TDeint, TMM2, FieldDiff, VariableBlur) into one DLL and makes it work with multithreading. The output does not depend on `Prefetch` or on the order in which frames are requested.

Unpack the zip from [Releases](https://github.com/DeepRegular/DecombUCF/releases) and copy `x64/DecombUCF.dll` to `plugins64+`.

```
DecombUCF(th_mode=5)
...
Prefetch(4)
```

- Arguments, their order and their defaults are those of the script function. `frame_cache` is accepted and ignored.
- Remove any script function named `DecombUCF`: it takes precedence over an autoloaded plugin. If you cannot, call `DecombUCF_DecombUCF()` instead.
- Needs 64-bit AviSynth+ 3.7.1 or later and 8-bit YV12, YV16 or YV24 input of at least 64x64. `debug=5` also needs ImageSeq.dll.
- **The script function may have been doing nothing on your system.** In the public source of TIVTC, `CFieldDiff` returns a large negative number for 8-bit clips, so every frame passes as clean. This was seen in a clang build and has not been checked with the released DLLs. If `ScriptClip("""Subtitle(String(CFieldDiff(nt=0, chroma=true)))""")` shows a negative number, you are affected, and the plugin will start to change frames that used to pass untouched.
- With a corrected `CFieldDiff`, the output was bit-identical to the script function in the tests. The exceptions are widths where a measured plane is not a multiple of 4 (VariableBlur reads uninitialised memory there), and parts of the `debug=2` and `debug=5` output.
- In those tests it ran 1.4 to 2.8 times as fast as the script function on one thread, and about 8 times as fast with `Prefetch(4)` when every frame had to be rebuilt.
- Tested under Wine, not yet on a real Windows machine.

Licensed under GPL-2.0-or-later. The original `DecombUCF` script function was published by tyottoenc on [their blog](http://tyottoenc.blog.fc2.com/blog-entry-9.html) in 2015; the plugin follows a variant that uses TMM2 in place of TMM. This is not a release by any of the original authors.
