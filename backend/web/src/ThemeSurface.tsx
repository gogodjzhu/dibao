import { useEffect } from 'react';
import { theme as antdTheme } from 'antd';

/**
 * 让页面底色跟随 AntD 主题。
 *
 * ConfigProvider 只负责组件换肤，不会设置 body 背景；登录、注册、配对这类
 * 没有 Layout 包裹的独立页面在暗色模式下会只剩卡片是深色。这里统一把
 * colorBgLayout 写到页面背景，并同步 color-scheme 让滚动条与原生控件跟随。
 */
export function ThemeSurface({ dark }: { dark: boolean }) {
  const { token } = antdTheme.useToken();

  useEffect(() => {
    document.body.style.background = token.colorBgLayout;
    document.documentElement.style.colorScheme = dark ? 'dark' : 'light';
  }, [dark, token.colorBgLayout]);

  return null;
}
