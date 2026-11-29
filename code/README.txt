入场 Evently — 活动票务与报名系统（实验三）
作者资料：张科杰 / 241870025
实现语言：C++17；构建：CMake；数据库：SQLite；密码与令牌：OpenSSL。

一、项目内容
include/evently/：领域类型、服务接口、RAII数据库接口。
src/：认证、活动审核、报名候补、检票、统计导出、通知任务与命令行。
tests/：独立C++业务测试（包括真实并发连接与故障注入）。
vendor/：SQLite 3.51.1及nlohmann/json 3.11.3，第三方代码不计入实现行数。
examples/：场次配置和重要修改的JSON样例。

二、构建与运行（推荐先看--help）
Linux要求：C++17编译器、CMake >=3.20、Ninja或Make、OpenSSL开发包。
SQLite和JSON头文件已经随包提供，构建不需要再联网下载这些依赖。
在code目录执行：

  cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
  cmake --build build --parallel 2
  ctest --test-dir build --output-on-failure
  ./build/evently help

可选安装及二进制打包：
  cmake --install build --prefix ./install
  cpack --config build/CPackConfig.cmake -B packages

本次实际验证环境为Linux x86_64 / GCC 14.2 / OpenSSL 3.5.7。
Windows可采用MSYS2 UCRT64工具链安装GCC、CMake、Ninja及OpenSSL后在该终端构建；
也可用MSVC和vcpkg的OpenSSL工具链。

三、最快体验（无需手工管理令牌）

  ./build/evently --db data/demo.db demo
  ./build/evently --db data/demo.db console

菜单输入1登录。六个演示账号的密码均为 DemoPass!2026：
  admin_demo：参与者+管理员；organizer_demo：参与者+组织者；
  checker_demo：参与者+检票人员；alice_demo、bob_demo、carol_demo：参与者。
演示普通票容量为1，alice_demo已报名，bob_demo候补中；嘉宾票仍有剩余名额。
可以先登录alice_demo取消报名，再登录bob_demo查看递补凭证。
演示验票时间在未来；真实时间到达前会正确拒绝验票，不提供跳过时间的生产命令。
所有测试时间推进只在C++测试注入的Clock中发生，不会改变操作系统时钟。

演示只写入全空数据库，不覆盖已有数据。需要重置时选择另一个--db文件。
正式使用须创建独立数据库，不应使用演示密码：
  ./build/evently --db data/real.db init-admin --account your_admin
程序会隐藏密码输入。普通用户用register创建，只能得到参与者基础角色。

四、命令行会话与完整操作
执行login后返回token；后续使用EVENTLY_TOKEN环境变量或--token。
推荐使用交互菜单，避免令牌出现在命令历史中。
密码可通过EVENTLY_PASSWORD变量传入（用完应清除），或隐藏交互输入。
--password仅为本地自动化演示保留；生产口令不要写入脚本、Git或报告。

组织者：create-event -> add-session -> add-ticket -> submit；
管理员：reviews -> review --approve；
参与者：discover -> detail -> signup或满额主动waitlist -> my-registrations；
组织者：authorize为指定场次分配检票人员；
检票人员：check-in --session ID --credential CODE。
check-in支持手工输入，也支持键盘模拟型扫码器输入同一凭证字符串；未接入摄像头扫码。

时间配置必须携带时区，例如2026-12-12T14:00:00+08:00，数据库统一保存UTC秒。
例：add-session --event ID --file examples/session.json。
例：request-change --event ID --file examples/change.json。
样例中的占位ID和日期需按实际活动修改，不能直接指望它们已存在或仍未截止。
已发布活动的变更在审核前不会覆盖有效数据，驳回必须提供原因。

导出示例：export --event ID --status REGISTERED --output roster.csv。
只有所属组织者可以导出；管理员不因此自动获得名单导出权限。
先生成完整CSV再写临时文件并改名，失败返回非零退出码，不覆盖现有文件。
生成阶段记录EXPORT_CSV，文件保存阶段记录EXPORT_FILE，二者结果可分别追溯。

五、后台任务与持久化
一次执行：worker（需要管理员token），执行候补截止失效、缺席与站内通知投递。
持续执行：worker --watch --interval 30；使用Ctrl+C退出。
interval是原型调度参数，不是需求承诺的通知或处理时限。
会话默认8小时，长时间运行任务需重新登录；会话失效会退出并明确报错。
业务资格检查直接读取服务器当前时间，即使worker未运行，也不能绕过报名截止。
程序重启后使用同一--db文件，业务数据、幂等结果与未投递事件仍保留。
数据库使用WAL模式，不要在应用运行时只复制.db文件而遗漏-wal数据。
本机有数据库文件读写权限的人属于可信操作者；程序不是网络服务或操作系统安全沙箱。

六、原型决策
1. 角色允许兼任，注册保留参与者角色，撤销角色及场次授权对后续请求立即生效；
   不允许撤销最后一位管理员。它们是实现选择，不是原需求已确认细则。
2. 报名区间采用[signup_start,signup_end)，验票采用[check_start,check_end)。
3. 容量限制为1至100000；联系方式只检查非空和长度，不虚构特定手机号格式。
4. 关键词匹配活动名称/简介，城市和类别精确匹配，日期按场次开始时间半开区间筛选；
   仅查询已发布且有未取消场次的活动。这些查询语义仍应与需求方确认。
5. 同一活动只接受一份待审重要修改，使用base_version防止覆盖并在批准时复查容量。
6. 退出候补用active=false和withdrawn_at保留历史，不擅自新增业务状态；
   WAITING且active=false并带withdrawn_at表示已退出，不能再递补，不占正式名额。
7. 取消范围保留既有签到事实；取消容量统计展示明确标注“原型口径”，不承诺未确认口径。
8. 平台统计暂按活动状态汇总；名单字段采用最小实用集合与一致快照，仍待确认。
9. 日志未设自动删除，实际保留超过180天；不宣称具有审计防篡改或灾难恢复能力。
10. 采用SQLite BEGIN IMMEDIATE串行化写事务，与实验二PostgreSQL方案不同；
    适合课程本机原型，未对暂定性能指标进行验收，也不宣称适合高并发部署。
11. 没有HTTP接口或GUI，业务服务类可被后续桌面界面或测试程序复用。
12. 最终有效数据以数据库COMMIT成功为准；通知失败不回滚报名，未投递事件可重试。
    异常断电与跨数据库/文件系统崩溃恢复不在本次验证范围。

七、风格与检测
遵循Google C++格式，.clang-format固定100列及控制语句括号。
可用 clang-format --dry-run --Werror include/evently/*.hpp src/*.cpp tests/*.cpp。
可用 cpplint --recursive include src tests。
CPPLINT.cfg仅放行本项目使用的C++17头文件、.hpp头文件保护命名和版权说明等规则；
构造函数初始化列表存在一处局部缩进误报，已用明确NOLINT标记，未关闭其他缩进检查。
工具安装示例：pip install cmake ninja clang-format cpplint（这是开发工具，不是Python实现）。
ASan/UBSan：cmake -S . -B build-asan -DEVENTLY_SANITIZERS=ON -DCMAKE_BUILD_TYPE=Debug，
然后构建并ctest；MSVC不使用本配置中的GCC消毒器选项。
