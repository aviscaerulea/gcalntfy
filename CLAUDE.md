## 開発環境

- Visual Studio 2022 または Build Tools（C++20、MSVC）
- vcpkg（`VCPKG_INSTALLATION_ROOT` 環境変数、または PATH 上で解決する。libebur128 はビルド時に自動導入）
- Task、PowerShell 7（`pwsh`）
- `rm`、`cp`、`mkdir` を含む coreutils（Git Bash 等。Taskfile が使用する）

## ビルド方法

```shell
task build    # ビルド（out/gcalntfy.exe）
task release  # リリースビルド + zip 作成
```

ビルド前に `.env` を作成する。次に GCP の OAuth クライアント情報を設定する。

```
GOOGLE_CLIENT_ID=xxxxxxxxxxxx.apps.googleusercontent.com
GOOGLE_CLIENT_SECRET=GOCSPX-xxxxxxxx
```

## 実装上の注意点

### 多重起動の制御

新しいプロセスを優先し、名前付き Job Object で旧プロセスを終了させてから、同じ Job に自プロセスを入れる。

- Job のハンドルは、`JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE` を付けているため、プロセスの終了まで閉じない
- Job に入らずに起動すると、次に起動したプロセスがこのプロセスを終了させられず、多重常駐になる
  - 旧プロセスの終了を確認できない場合と、Job の作成か登録に失敗した場合は、警告をログに残し、Job に入らずに続行する
- `JOB_OBJECT_LIMIT_SILENT_BREAKAWAY_OK` は、ShellExecute で開くブラウザやエディタを Job の外へ出すために付ける
  - `BREAKAWAY_OK` では外へ出ず、旧プロセスの終了と同時に Windows がブラウザやエディタも強制終了する

### ミュートと強制終了の排他

ほかのアプリに掛けたミュートは gcalntfy を強制終了しても Windows が元に戻さないため、新しいプロセスは名前付きミューテックス（`InstanceGate`）でミュートの解除を待ってから旧プロセスを終了させる。

- 通知音のスレッドは、`duck_targets` の設定があるとき、ミュートから解除までミューテックスを保持する
- 起動処理は、旧プロセスを終了させる前にミューテックスを取得し、自プロセスを Job に入れるか、入れずに続行すると決めた時点で解放する
  - 取得を待つ上限は 30 秒で、超えたら警告をログに残し、保持せずに続行する

## 参考

- README.md
