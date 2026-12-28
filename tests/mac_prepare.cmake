# 起動失敗の通知中に終了要求が届いても、終了処理を呼べない順序にする。
file(READ "${CMAKE_CURRENT_LIST_DIR}/../src/mac/app_mac.mm" source)
string(FIND "${source}" "if (!prepare()) return 1;" prepare)
string(FIND "${source}" "NSApp.delegate = g_app_delegate;" delegate)
if(prepare LESS 0 OR delegate LESS_EQUAL prepare)
    message(FATAL_ERROR "終了要求の登録は prepare 成功後に行うこと")
endif()
