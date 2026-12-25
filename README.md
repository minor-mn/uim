# uim

機能を減らした vim クローンです。
Cで書かれています。macOS (ARM64) と Linux (AMD64・ARM64) で動作します。
シンタックスハイライトだけはぎりぎり付いています。

## インストール

```bash
curl -fsSL https://raw.githubusercontent.com/minor-mn/uim/main/scripts/install.sh | sh
```

`~/.bash_profile` などシェルの設定ファイルに次の2行を足します。
1行目は、uim をいつものエディタにするときだけ要ります。

```bash
export EDITOR="$HOME/.local/bin/uim"
export PATH="$HOME/.local/bin:$PATH"
```

足したら、読み込み直します。

```bash
source ~/.bash_profile
```

消すとき（`~/.config/uim/color.json5` だけ残します）:

```bash
curl -fsSL https://raw.githubusercontent.com/minor-mn/uim/main/scripts/uninstall.sh | sh
```

## できること

概ねvimです。高度なカーソル操作のキーバインドや画面分割はありません。
押してみて効かなければ「ああ無いんだな」と諦めてください。

## 文字コードと改行コード

基本的にUTF-8のみと考えてください。

| 文字コード | 判定のしかた |
|---|---|
| UTF-8 | UTF-8 として正しく読めるとき（BOM なし） |
| UTF-8 BOM | 先頭が `EF BB BF` |
| UTF-16LE | 先頭が `FF FE`（BOM 付きのみ） |
| UTF-16BE | 先頭が `FE FF`（BOM 付きのみ） |
| UTF-32LE | 先頭が `FF FE 00 00`（BOM 付きのみ） |
| UTF-32BE | 先頭が `00 00 FE FF`（BOM 付きのみ） |
| CP932 | UTF-8 として読めず、CP932（Windows の Shift_JIS）として正しく読めるとき |

- どれにも当てはまらないファイルは、UTF-8 として読み、読めないバイトは置き換えます。
- CP932 のファイルに、CP932 で表せない文字（絵文字など）を入れると、保存せずに `E513` のエラーを出します。

| 改行コード | |
|---|---|
| LF | `\n` |
| CRLF | `\r\n` |
| CR | `\r` |

- ファイルの中で最初に出てくる改行で判定します。改行がないファイルと新しいファイルは LF です。
- 改行コードが混ざっていても表示は崩れませんが、保存すると判定した1種類にそろいます。

## 色

`~/.config/uim/color.json5` で変えられます。書き方はファイルの先頭にあります。
省略時は既定（[config/color.json5](config/color.json5)）です。
対応言語は [src/languages.c](src/languages.c) にあります。

## ビルド

clang か gcc と make が要ります。

```bash
make -j8
```

`build/uim` ができます。このファイル1つで動きます。

## 長所

### JS互換の正規表現

正規表現エンジンは [QuickJS](https://github.com/bellard/quickjs) の libregexp です。

### シンタックスハイライト

エンジンは [tree-sitter](https://github.com/tree-sitter/tree-sitter) です。

### リモートから (リモートへ) ペースト

ファイルマネージャーとして [fm-ee2e-swift](https://github.com/minor-mn/fm-ee2e-swift) を使った場合と、SSHクライアントとして [ciphr-sshc](https://github.com/minor-mn/ciphr-sshc) を使った場合に限り、uim から uim へのヤンク→ペーストをローカルと同様に行えます。ほとんどこれがやりたかっただけです。

### 単一バイナリで非外部依存

install.shが成功したら必ず (たぶん必ず) 動きます。

