## 開発環境

- Visual Studio 2022 または Build Tools（C++20、MSVC）
- vcpkg（`VCPKG_INSTALLATION_ROOT` 環境変数、または PATH 上で解決する。libebur128 はビルド時に自動導入）
- Task、PowerShell 7（`pwsh`）
- `rm`、`cp`、`mkdir` を含む coreutils（Git Bash 等。Taskfile が使用する）

## ビルド方法

```shell
task build    # ビルド（out/gcalntfy.exe）。起動中の gcalntfy を強制終了する
task test     # 単体テストのビルドと実行（tests/）。.env は要らず、起動中の gcalntfy も止めない
task release  # リリースビルド + zip 作成。起動中の gcalntfy を強制終了する
```

ビルド前に、ユーザーが `.env` を作成して GCP の OAuth クライアント情報を設定する（AI は `.env` を読み書きしない）。

```
GOOGLE_CLIENT_ID=xxxxxxxxxxxx.apps.googleusercontent.com
GOOGLE_CLIENT_SECRET=GOCSPX-xxxxxxxx
```

## 実装上の注意点

### 多重起動の制御

新しいプロセスを優先し、名前付き Job Object で旧プロセスを終了させてから、同じ名前の Job を作り直して自プロセスを入れる。

- 旧プロセスを終了させたときは、その Job のハンドルを閉じて作成を再試行し、名前が空いて新しい Job を作れるまで待つ
  - 終了させた Job を使い回すと、生存プロセス数（`ActiveProcesses`）が 0 になった直後の登録がアクセス拒否で失敗する
  - 新旧のプロセスが、起動元の作った別々の Job の中で起動していると、使い回した Job への登録は再試行しても失敗し続ける
  - 上限まで待っても名前が空かない場合に限り、警告をログに残し、残っている Job への登録を試す
- Job に入ったときは、`JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE` を付けているため、Job のハンドルをプロセスの終了まで保持する
- Job に入らずに起動すると、次に起動したプロセスがこのプロセスを終了させられず、多重常駐になる
  - Job の作成に失敗した場合は、警告をログに残し、Job に入らずに続行する
  - Job への登録に失敗した場合は、次の起動で Job を作り直せるようにハンドルをすぐに閉じ、同じように続行する
- `JOB_OBJECT_LIMIT_SILENT_BREAKAWAY_OK` は、ShellExecute で開くブラウザやエディタを Job の外へ出すために付ける
  - `BREAKAWAY_OK` では外へ出ず、旧プロセスの終了と同時に Windows がブラウザやエディタも強制終了する

### ミュートと強制終了の排他

ほかのアプリに掛けたミュートは gcalntfy を強制終了しても Windows が元に戻さないため、新しいプロセスは名前付きミューテックス（`InstanceGate`）でミュートの解除を待ってから旧プロセスを終了させる。

- 通知音のスレッドは、`duck_targets` の設定があるとき、ミュートから解除までミューテックスを保持する
- 起動処理は、旧プロセスを終了させる前にミューテックスを取得し、自プロセスを Job に入れるか、入れずに続行すると決めた時点で解放する
  - 取得を待つ上限は 30 秒で、超えたら警告をログに残し、保持せずに続行する

## 参考

- README.md
- constitution.md
- spec.md
