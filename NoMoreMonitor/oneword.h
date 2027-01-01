#pragma once
#include <windows.h>
#include <wchar.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * 一句话（一言）API 获取：用于开启「一言副文」后替换弹窗正文。
 * 同步阻塞调用，必须在后台线程中使用；timeout_ms 为连接/读取超时。
 * 默认接口 https://v1.hitokoto.cn/?encode=text 返回纯文本；
 * 也兼容默认 JSON 接口（自动提取 hitokoto 字段）与任意返回纯文本的 API。
 * 成功返回 true 并把文本写入 out（UTF-16，已去除首尾空白/换行、超长截断）。
 */
bool oneword_fetch(const wchar_t* api_url, wchar_t* out, int out_cap, DWORD timeout_ms);

#ifdef __cplusplus
}
#endif
