# src 组件只注册入口文件；全部业务组件在 lib/ 下自注册（无特例）。
idf_component_register(
    SRCS "main.cpp"
    INCLUDE_DIRS "."
    PRIV_REQUIRES app_core)
