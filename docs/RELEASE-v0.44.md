# nikque GUI 0.44 (2027-01-01)

## 日本語

book を誤って上書きする操作を防ぎます。同梱のエンジンは v4.5.5-nikque.40 と v4.5.5-heath.26.2（64 枠）です。

- ほかのエンジンが使う book は、別名保存やスクリプトの出力先に指定できません。中身を確認したいときは、別の名前でコピーして開いてください。
- 日本語や空白を含む場所に自分の book があるとき、一時フォルダーを経由する `book save` が失敗する不具合を直しました。
- つながらなかった共有フォルダーに再び接続できたら、すぐ保存できます。
- エンジンの設定でログの保存先が book・評価ファイル・棋譜と重なるときは、理由を表示して起動を中止します。
- `option-file` の参照は、最初の設定ファイルを含めて 16 段までです。参照先がなければ警告を表示して読み飛ばします。参照が循環する場合、16 段を超える場合、ファイルがあっても内容を確認できない場合は起動を中止します。
- 学習の進み具合の表示で、日本語のファイル名が文字化けする不具合を直しました。
- エンジンの再起動が終わるまで、スクリプトは次の行に進みません。比較用エンジンの起動や予約した学習の開始に失敗したときも、待ち続けずに停止します。

### 内部の変更

- 一時ファイルのロックと後片付けを見直し、ほかのウィンドウが使っているファイルを残します。
- book から棋譜リストを作るときは、処理を始める前に画面の設定を読み取ります。

**未確認**：配布版での動作はまだ確認していません。

## English

This version protects books against accidental overwrites. The bundled engines are v4.5.5-nikque.40 and v4.5.5-heath.26.2 (64 slots).

- Save As and scripts can no longer overwrite another engine’s book. To inspect that book, open a copy under a different name.
- Fixed a `book save` failure when saving the current book through a temporary folder if its path contained spaces or Japanese characters.
- Saving works as soon as an unavailable network share reconnects.
- If a log would overwrite a book, evaluation file or game record, the GUI explains the conflict and cancels engine startup.
- The GUI follows `option-file` references up to 16 levels including the initial file. It warns and skips missing references. A cycle, a deeper chain or an existing file that cannot be read stops startup.
- Fixed garbled Japanese file names in the progress display of book learning.
- Scripts wait for an engine restart to finish before continuing. They stop if the comparison engine or a queued learning job fails to start.

### Internal changes

- Temporary file locking and cleanup now preserve files in use by other windows.
- When creating a game list from a book, the GUI reads the settings before starting the background task.

**Unverified**: The release binaries have not been tested yet.
