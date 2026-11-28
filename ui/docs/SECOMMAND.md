# SECOMMAND 开发教程与函数参考

`.secmd` 保存代码与积木布局；代码和积木模式可切换。本教程介绍语言用法、控件和函数参数。

## 5.19 R34：指定游戏 SDK

当前游戏 SDK 可在 AI 编程中按类、函数和参数查询；蓝图函数可导出可读逻辑。

## 5.18：每文件 AI 编程 Agent

每个文件标签页右侧有独立 AI 编程栏；右上“AI 编程”或栏内“收起”控制显示。会话、多个会话切换、代码检查点按文件ID隔离保存到本机；**服务选择、网站账号/加密密码/模型、自定义 API 地址/格式/Key/模型、思考强度和预算在全部文件与全部会话共用**。关闭再开 SEMOD 通过编辑器自动恢复文件ID、会话与共用配置。不自动发送请求或恢复执行。关闭文件会停止其 AI 和调试 Worker；主动创建的后台任务保留在后台任务列表，可查看源码或终止。

首次默认 **SEMOD 网站服务**。在“AI 服务 / 共用设置”填写 `vip.sedet.top` 的用户ID、用户名或邮箱及密码，点击 **登录并获取可用模型**，从下拉框选择网站模型，再保存设置。需要网站有效 Ultra / Ultra+ 权益；SEMOD 内原 Pro 权限校验仍生效。获取模型会提交账号密码到固定 HTTPS 接口 `/api/get_secommand_coding_agent_available_models.php`，读取 `available_models` 中逗号分隔的名称，去除空项、两端空白及重复项，保留服务器顺序。每轮编程请求以 `model_name` 发送所选名称；服务端决定其可用性和实际模型，不允许客户端覆盖服务端地址或密钥。账号密码变化会清空旧下拉选项，需要重新获取；登录查询不会执行编程任务。查询失败首次后最多重试5次，点击停止或切换/关闭文件可取消。不会打开窗口就自动验证密码或请求模型。

网站服务支持模型选择、思考强度和输出预算，无需填写上游 API Key。额度和用量可在步骤详情查看；服务暂时失败时可重试。

“最大输出 tokens”范围为 **1024..10,000,000**，默认 8192。Anthropic 固定思考预算为 1024..9,999,999，且必须小于最大输出。实际可用额度和模型上限以服务商为准。

需要其他服务时，将“AI 服务”切换为 **自定义 API（高级）**，展开二级菜单填写 OpenAI Chat Completions 或 Anthropic Messages 基础地址、模型名和 API Key；例如 `https://服务商/v1`，程序分别补 `/chat/completions` 或 `/messages`。只允许 HTTPS，本机开发服务允许HTTP。网站密码与自定义 Key 分别使用 Windows 当前用户加密保存，不写入对话或插件。已有自定义配置升级后保留其选择，不强制清空。思考强度按所填模型的实际支持选择，默认不传。Anthropic 可以选择自适应或固定思考预算；固定预算小于最大输出。服务商不支持参数时显示真实错误，不偷偷换模型或重放操作。服务商必须支持所选格式的原生工具调用；单纯返回文本的接口不能执行 Agent 工具。

只填根域名时自动补`/v1`：OpenAI的`https://subapi.kolostu.top`实际请求`https://subapi.kolostu.top/v1/chat/completions`，模型照填`gpt-6.1-sol`；也可明确填写`https://subapi.kolostu.top/v1`或完整`/v1/chat/completions`。已有自定义前缀如`/apis/v1`保持原样，设置里显示实际请求路径。完整路径与API格式不匹配会在发送前报错，不会偷偷切换协议或模型。

服务返回网页、空白、截断或错误响应时会显示失败原因。请确认 API 地址、格式和模型正确；失败不会自动重复已完成的游戏操作。

“保存设置”一次即可在其他文件/新会话使用。已有正在执行的 Agent 保持启动时配置，下一次发送使用新配置；不会中途更换服务商或模型。R26旧版按文件保存的配置会首次迁移：优先当前文件，再检查其他已打开文件；已存在共用配置后不会被旧文件覆盖。旧Key无法解密或迁移保存失败会显示错误并保留旧记录，用户可重新填写保存。共用设置写入成功后才更新内存。

### Markdown 与语言知识

展开步骤后，用户要求、模型行动说明与最终答复支持标题、列表、粗体、引用、表格、行内代码和多行代码块。工具参数、执行结果和错误保持原始结构化文本，便于核查。浅色/深色随主界面主题。模型提供的HTML只显示为文本，图片不自动加载，链接只允许http/https，禁止javascript/data/file等地址，避免回复触发脚本或自动外联。

AI 可查询完整语言参考、函数签名和教程。游戏类、UE 函数、中文常量和变量可按名称检索。不要将 JavaScript 等其他语言的语法直接用作 SECOMMAND。

`read_documentation` 默认读取完整教程，可用`index:true`列章节、`section:"章节标题"`定位、`query:"关键词"`全文搜索、`document:"language"`读取语言参考。每页最多24000字符，next_offset是文档绝对偏移，续页时不要再传section/query。具体游戏函数、1517项基础UE、中文常量和扫描结果仍由模型调用search_catalog/get_function取真实定义；框架不会为构建语言知识自动扫描、调用游戏或执行代码。

模型原生发起工具调用，宿主执行并将结果回传，模型再决定下一步。没有关键词规则代替AI执行，也没有固定先扫描/先运行/生成后自动运行的流程。步骤默认折叠，展开能看行动说明、工具参数、返回值、错误和用量；它们是可核实的操作记录，不是模型隐藏思维链。Agent 不设轮数上限，旧 maxRounds 设置自动忽略；持续到模型最终答复或用户停止；普通模式还会在请求重试耗尽后停止，长任务模式持续重试。单次调试100ms..120s，有界Worker，随时停止。停止会取消HTTP并清理调试运行的Hook/资源，不自动逆转已经完成的游戏操作。

### 长任务上下文与按需查询（R29）

很长的会话仍可分页查询；既有对话及搜索结果保留在本机。

AI 可按需读取较早的会话和工具结果。请通过会话版本切换或历史查询查看完整记录。

48项工具包含插件设计器与按需检索：search_catalog只返回匹配名称与精确身份摘要，支持cursor；search_classes搜索已有完整扫描的类。get_class_info先返回父类、直接/继承函数和变量数量、元数据缺失状态；list_class_members按functions/properties、include_inherited、query、cursor/limit分页，最多50项。没有本次启动完整扫描时明确报状态，不自动扫描，更不会把整个SDK发送给模型。函数参数细节通过get_function单独获取。

get_function、蓝图导出及超过12000字符的大结果先只返回result_id、session_id、字符数、行数、格式及状态摘要。完整文本保留在当前会话消息中，read_result(result_id,offset,length)每页1..16000字符，next_offset为续读位置，null表示结束；search_result(result_id,query,offset,limit)按字面关键词搜索，最多30条，返回行号/位置/片段，无正则执行。结果ID严格限本文件本会话；读取缓存不重查UE。read_document也支持offset/length按当前源码分页（最多24000字符），revision变化后重新读取再编辑。

`prepare_blueprint` 准备可读蓝图逻辑，先返回字符数、行数和结果 ID，再用 `read_result` 分页读取或 `search_result` 搜索。`dump_blueprint` 可读取指定游标的一页。结果会标明完整、部分、原生无函数体或解析失败；不恢复原始节点布局，也不反编译 C++。

普通模式下，所有 AI 模型请求（HTTP/网络/解析/流式错误）失败后自动重试5次，即首次请求加5次重试；0.5、1、2、4、8秒等待可随时停止。勾选会话栏下方的“长任务模式”后，超过5次仍继续重试，间隔0.5、1、2、4、8、16秒，随后最多30秒；显示实际错误、累计次数和恢复状态。开关按文件保存，同文件会话及其设计器共用，其他文件独立；本轮以开始时开关为准，运行中不可切换。上下文超长时同时缩短历史。只重发模型请求，已执行工具不重放。工具错误反馈给AI，由AI决定查询、修正或继续；有副作用操作必须核实结果再决定是否重试。游戏断连/用户停止立即停止，权限、唯一调用速率、Worker/游戏线程分工和停止清理继续生效。日志显示“整理上下文”与缓存大小；展开可核查，用户无需为本地旧限制另建会话。

### 编辑对话及版本（R33）

用户消息和 AI 最终回复均可编辑，包括下方已有后续对话的中间消息。“保存版本”建立新分支，“保存并发送”从修改后的用户指令继续；原版本及其后续对话完整保留。底部左侧是当前版本序号，右侧是累计修改次数：原始版0，第一次修改1，例如`0/3`为原始版且累计修改3次。可用箭头或下拉切任意版本，每个版本保留自己的后续对话，重启后恢复。切换后模型只接收当前分支，结果/历史分页也只在该分支查找。

切换只改变AI上下文，不回滚实际代码、布局或游戏，不重复旧操作。工具调用、结果与执行步骤不可编辑。代码/布局恢复使用相应检查点；后台任务仍在任务列表独立管理。运行时不能编辑或切换版本。修改后的AI回复为用户编辑文本，不附用原服务商的签名思考块。

### 游戏 SDK 搜索与蓝图理解（R33）

Agent内嵌当前 `SDK_20261102` 游戏Dumper8 SDK（1904文件），不会整体发送。`search_game_sdk(query,kind="files",cursor=0,limit=20)`按文件名定位游戏类；`kind="text"`通过内嵌ripgrep字面搜索，可用`file`限定返回的精确相对文件名。`read_game_sdk(path,start_line,line_count)`按行分段读，start_line从1开始，最多200行；依据next_line继续。

先查类的`classes.hpp`继承、变量和函数声明，再查`parameters.hpp`参数，再用`get_function`核对运行时精确签名；行为不明时`prepare_blueprint`/`dump_blueprint`导出实际蓝图逻辑，按`read_result`/`search_result`分段阅读。`functions.cpp`只是ProcessEvent包装，不能当成蓝图实际逻辑或原生游戏C++实现。SDK声明是编译时快照，执行前以实际反射为准。模型决定检索和导出顺序，宿主不根据用户关键词擅自执行游戏动作或扫描。

SDK检索只读取内嵌数据，无任意磁盘路径或命令接口。独立宿主线程和分页/时间预算约束搜索，不占游戏线程。游戏对象仍遵守当前World与弱句柄校验。

### 插件设计器 AI 开发（R30）

打开“插件设计器”，右侧“AI 开发”与当前文件共用同一个Agent/会话，API设置全局共用，聊天与布局按文件隔离保存；关闭设计器面板返回原位置，不重新开一套对话。设计器AI展开/折叠状态独立保存。

可以要求“生成一个计数器界面，复选框启用、数值输入范围1到100，按钮增加计数，文本显示结果，并模拟点击确认”。AI先用read_plugin_ui查看实际设计/schema/修订/绑定，再修改代码和布局。支持文本框、多行文本、文本、多行文本标签、按钮、数值框、列表、下拉、复选框、音频文件选择10种控件。每行水平、行间垂直、stretch控制伸展。数值范围/步长、只读、确认框、参数持久化均沿用真实插件schema。

- read_plugin_ui：当前元信息、完整ui.rows、布局revision、源码source_revision、选中控件及顶层变量/函数签名。
- validate_plugin_ui(design,source可选)：实际解析器和绑定/类型/范围校验，不提交或执行。
- replace_plugin_ui(revision,source_revision,design,source可选)：原子提交布局及源码；手动改动后旧修订会拒绝，不覆盖。打开的设计器立即同步。打包密码/不可读/输出路径仍由用户选择，AI无法读取密码或任意保存文件。
- simulate_plugin_ui(actions,variables,timeout_ms,confirm)：实际插件渲染器/解析器/Worker，按row/control零基坐标click或change；change带value。最多32交互、32变量，100..15000ms，异常/超时清理Worker和临时DOM。返回变量/控件文字/日志，确认框由confirm布尔值模拟。模拟禁止真实游戏操作及网络请求，涉及UE的回调会明确报错，不伪造成功；UE部分按用户目标另用执行/查询工具验证。
- preview_plugin_ui：打开原独立模拟预览，供用户查看；返回“已请求打开”不等于视觉验收。不会自动打包/安装插件。
- list_plugin_ui_checkpoints / restore_plugin_ui_checkpoint：查看及恢复本文件本会话的代码+布局检查点，需最新双修订，最多20份/约4MiB。原源码检查点仍仅恢复源码。

绑定变量必须为顶层声明，getter无必填参数；按钮回调无必填参数，其他控件回调可无参，或使用value（列表也可index）作为第一个参数。复选框bool、数值int/float、文本/file为string、列表选中int，列表内容string[]。bind/getter互斥；可编辑控件不能绑定const。参数保存仅恢复值，不重复执行游戏动作。不接受HTML、CSS、JS及任意文件/网络接口。

### 插件交互与响应

按钮、输入框和 Tick 使用各自的插件函数与参数；执行中可查看状态和错误。已执行的游戏动作不会因界面刷新自动重放。

### Agent 工具

| 能力 | 工具与行为 |
| --- | --- |
| 代码理解 | `read_document` 源码/修订号/分页，`read_result`/`search_result` 缓存结果分页/检索，`read_history_page` 完整历史分页，`read_selection` 当前选区/模式/图模型摘要，`read_documentation` 内置教程分页 |
| 编写与修改 | `preview_source` 语法和差异预览，`replace_source` 全文替换，`edit_source` 精确原子编辑；必须匹配最新revision，保留撤销记录 |
| 插件界面 | `read_plugin_ui`、`validate_plugin_ui`、`replace_plugin_ui`、`preview_plugin_ui`、`simulate_plugin_ui`，UI代码联合检查点 |
| 恢复 | `list_checkpoints` 列出AI改动前的检查点，`restore_checkpoint` 通过当前revision恢复；最多20份/约4MiB |
| 函数和类 | `search_catalog` 摘要分页检索，`search_classes` 搜类，`get_class_info` 查数量，`list_class_members` 分页列成员，`get_function` 完整参数，`get_class_properties` 分页变量，`find_instances` 当前世界实例 |
| 蓝图逻辑 | `prepare_blueprint` 生成逻辑缓存，`dump_blueprint` 按字节码cursor导出精确函数的赋值、调用、条件跳转、容器、类型转换等可读控制流 |
| 对象操作 | `read_properties` 读属性，`write_property` 写一个属性，`invoke_function` 精确UE函数调用；写完由模型决定再次读回验证 |
| 游戏查询 | `read_game_context` 当前世界/玩家，`trace_crosshair` 准心目标，`trace_actor` 某Actor前方目标与距离 |
| 资源 | `search_assets` AssetRegistry分页，只检索不加载；`scan_game_classes` 复用本进程完整扫描，不强制重扫 |
| 调试 | `validate_code` 实际解析器；`execute_code` 直接运行指定代码；`start_debug` 启动并保留独立Worker；`read_execution` 输出/结果/轨迹（可wait_ms最多1000ms）；`read_debug_variables` 查看变量；`call_debug_function` 调用调试代码定义的函数；`stop_execution` 取消 |
| 运行诊断 | `runtime_status` 受控任务与资源诊断 |
| 长期任务 | `start_background_task` 添加有名称的SECOMMAND后台任务，`list_background_tasks` 看本文件任务及源码，`stop_background_task` 仅停止本文件创建的任务 |

原功能、目标玩家、UE对象代次与游戏线程权限仍由原后端校验。没有向模型开放任意文件路径、HTTP工具、宿主invoke、授权内部接口或UE裸内存。代码执行继承全部原有SECOMMAND函数能力，但仍受原功能权限及唯一的每秒函数调用预算约束。源代码修改只修改当前文件，不代表执行成功。AI在其他标签页工作时会继续，切回可以看进度；同一文件不能并发两个Agent。

### 直接执行与保留调试上下文

可以直接告诉AI“执行这段SECOMMAND：`Print(6*7); return 42;`”，无需先改写当前文件。execute_code使用独立Worker和实际解析器，等待完成后返回status、value、logs、trace和耗时，支持错误分析后再次运行。它不会自动覆盖当前编辑器源码；若要求修改文件，AI仍须使用revision校验的编辑工具。

需要检查中间变量或调用自定义函数时，AI可选择start_debug，立即得到本文件运行ID，再用read_execution查询运行状态。代码完成后Worker保留，read_debug_variables按变量名读取值（最多32项），call_debug_function按名称与命名参数调用已定义函数，支持默认参数、多返回值和运行超时。运行中禁止排队读变量，避免等待死循环；先查询或停止。start_debug和函数调用均受100ms～120s超时、步数、权限及原调用速率限制。

保留上下文仅持续到本轮Agent结束、停止、关闭文件或下一次替换调试Worker；收尾会释放Hook/资源，不能借调试偷偷常驻。长任务使用start_background_task，用户可查看代码并终止。不同文件的调试状态互不访问，工具不会开放任意JS表达式求值。调试返回成功后，游戏效果仍需由AI查询真实游戏状态验证。

### Blueprint 实际逻辑导出

用户代码也可以调用 `DumpBlueprint("Function 包.类.函数", 0)`。返回 `statements[{offset,label,logic}]`、`next_cursor`、`done`、`decode_failed`、`decode_error`、`native`。用next_cursor续读，done前不代表完整函数；遇decode_failed应停止并报告未知指令，不猜后续逻辑。原生C++函数没有Kismet字节码，明确返回无函数体说明。这里还原的是UE4.27字节码逻辑及跳转标签，不承诺还原原始蓝图排版或C++源码。对象失效、未解析属性、无法转换名称会明确标记，模型应继续查实际参数和变量定义。

导出时在游戏线程复制至多1MiB脚本，逐页至多48条、约1ms目标预算；递归、容器、文本和表达式操作数都有硬界限。不会离线程读取UObject。普通SECOMMAND代码/循环/数学仍在Worker执行。

Agent框架参考公开Codex工具编排中的取消、工具结果回传与授权边界，API使用原生tool_calls或tool_use/tool_result；没有重写OpenClaw。实现文件为 secmd-coding-agent.js、secmd-coding-panel.js，HTTP取消在Rust api_transport.rs。

## 1. 第一次使用与目录位置

1. 启动游戏，在 SEMOD 连接 DLL 后打开 SECOMMAND。
2. 新建文件，先在代码模式运行 `Print("hello");`，执行记录应显示 hello。
3. 左侧分类选择“UE 基础（无需扫描）”，可直接找到玩家、Actor 坐标、传送、生成、销毁、碰撞、隐藏、世界时间等入口。
4. 需要游戏蓝图自己的类、函数或变量时，点击顶部“扫描”。进度会分别显示类与函数、函数参数、变量。
5. 扫描结果放在独立的“游戏类 · 扫描结果”模块，包含函数、变量及类。选择“游戏类（扫描结果）”后，可以按具体游戏类筛选；顶部显示已保存的数量。
6. SECOMMAND 与调试页共用本次 SEMOD 进程的完整游戏类目录。任意入口完成新版完整扫描后，其他入口及自动恢复代码直接复用，不能自动重扫；同时请求时等待同一轮扫描。手动点击“扫描”仍可在确认后重扫；取消或失败保留已有完整目录。旧格式部分扫描不算新版完整结果。关闭 / 重开窗口、切换文件仍保留；退出 SEMOD 进程后失效。

代码或积木都可以使用 UE 基础。开发者开关控制对象参数里的类选择辅助，不再隐藏已经扫描的积木。未连接游戏时可以编写代码、接线、阅读已有目录；执行游戏操作需要连接。

### 1.1 积木分类

| 分类 | 内容 | 需要全量扫描 |
| --- | --- | --- |
| UE 基础 | 常用 UE 入口、World / Class / Actor、Hook、结构体构造 | 否 |
| UE 扫描函数 | 运行时发现的 UFunction、实际参数与输出 | 是 |
| UE 扫描变量 | 变量读取积木，及 DLL 确认可写的设置积木 | 是 |
| UE 扫描类 | 返回指定 UClass 的零参数积木 | 是 |
| 当前文件函数 | 本文件声明的自定义函数和参数 | 否 |
| 逻辑与值 | 声明、赋值、分支、循环、异常、数组、回调、运算 | 否 |
| 语言函数 | 日志、等待、数学、JSON、类型转换 | 否 |
| SEMOD 功能 | 按功能控件生成的原生命令及参数 | 否 |

“全部分类”显示每类数量，展开分类可查看项目。每类独立分页，点击“再显示 40 项”继续，也可以点击组内的“全部显示”展示该组所有积木，或顶部“一键全部显示”展开当前筛选范围的全部分组。大量项目分帧添加，不在一次事件中创建全部 DOM；全部展示后仍能拖拽积木。搜索会检索整个目录，包含尚未展开或尚未显示的项目。用类名、函数名、中文说明或完整反射名均可搜索。修改搜索条件会恢复各组分页。

### 1.2 扫描快照的范围

完整扫描包含游戏 Blueprint 类及其函数和变量。基础 UE 库无需先扫描即可使用；地图专属类可能要求当前关卡已加载。

扫描分为“扫描类与函数”“读取函数参数”“读取类变量”三个阶段。界面显示当前阶段及进度；停止或报错会显示原因。首次扫描中断会在当前 SEMOD 进程的内存中保存进度，点击独立的“继续未完成扫描”按钮可继续；退出程序后未完成进度也清空。完成后的目录不会因换图自动重扫；类和函数调用会用完整名称检查索引。精确 Blueprint 类在新关卡未加载时，Class、DefaultObject 和扫描函数调用通过原有异步资产接口按需加载该类再解析，不自动重新扫描全游戏。地图包内卸载的类禁止这样重载，必须先进入对应地图；目录存在不代表旧 Actor 实例仍有效。真实函数执行失败不会重试，以免重复产生游戏副作用。

只要有保存的完整或部分扫描，手动点击“扫描”都会弹出确认框。点击“取消”或按 Esc 会保留原目录，不启动扫描；点击“确定重新扫描”才从头获取类、函数、参数、变量和实例目录。重扫期间其他窗口继续使用已有结果；重扫成功后替换本次启动共享目录，并移除旧扫描中已不存在的类、函数和变量积木。重扫失败或停止保留已有结果，可以再次尝试。“继续未完成扫描”才按断点续扫，不会与重新扫描混用。

扫描运行中可点击“停止扫描”。停止会等待当前已经发出的原生请求返回，然后退出扫描；按钮和状态会显示正在停止。运行中再次点击“扫描”，确认后先停止当前扫描，再从头开始；取消确认则继续当前扫描。若另一个窗口持有扫描锁，会立即显示“另一个窗口正在扫描”，可在该窗口停止或等待完成后重试，不会无限静默等待。

函数和变量元数据使用批量接口，每批最多 32 个函数或声明类，以 1,000 微秒为一片的目标预算。预算用完会返回续接位置，下次从尚未读取的函数或字段继续，而不是每个函数单独等待一帧。函数参数只遍历、序列化一次，输入、输出、引用参数、嵌套结构体与枚举信息保留。变量只读取声明类的字段，祖先类另行读取一次；选择派生类时，积木列表仍包含其祖先函数和变量。调试页面单个类的完整继承列表也保持可用。大型结构体的字段去重避免逐字段的平方增长。

预算在函数之间、变量字段之间检查；单个复杂结构体仍需完成当前参数描述后才能让出，不是可强行中断 UE 内存访问的硬实时保证。扫描没有增加全局每帧派发任务数，也没有把 UObject 指针移到后台线程访问。实际总耗时取决于当前已加载对象数量、复杂参数和游戏帧率。旧 DLL 不支持新批量接口时会明确报错，必须同步本包 DLL 和 EXE，不会静默退回慢速扫描。

完整扫描的临时类引用属于当前 World，不设置永久 GC RootSet；扫描完成、停止或失败会释放，原生切图即使不经过蓝图通知也不建立独立于 World 的 GC 根。已捕捉的切图会中断当前发现事务并提示重新扫描，保留原来完成的会话目录。普通资源列表只保留路径和文字。个别类或函数失效会记录为元数据告警；对应积木在调用时按当前游戏状态重新读取元数据。连接、权限及其他错误仍会中止并显示具体原因。类列表完成后即可看到类积木；参数阶段完成后补充函数积木，变量阶段完成后补充变量积木。扫描采用有时间预算的分页请求，不改为游戏线程上的一次全量扫描。

扫描结束时左上角显示实际取得的类、函数和变量数量。后端返回的字符串错误、错误对象和普通 Error 都会转换为可读提示，不再只读取 error.message。失败时显示正在读取的函数 / 类完整名和错误原因，并自动展示已有结果；存在部分结果不代表整次扫描完成。没有返回完整目录时不会显示“扫描完成”。“查看游戏类”会清除搜索和类筛选，避免已有结果被旧筛选条件隐藏。

R25 补丁用 Install.cmd / Install.ps1 完整安装，同步 DLL、UI 源码和项目根目录 EXE。src-tauri/target/release 是本机编译输出，本包不覆盖该缓存目录。界面资源内嵌在 Release EXE 中，只替换源码或保留旧 EXE 不会更新已编译的界面。安装后启动项目根目录的 semod-v5.exe；若自行编译，先同步本包 UI 源码再构建。

免费版使用游戏连接启用关卡相关操作。SECOMMAND、插件与 OpenClaw 均已开放。网站和模型服务各自要求账号或 API Key。

后端仍校验游戏连接、目标玩家及对象生命周期。游戏断连时，当前运行会在下一次连接检查时停止。文件与已保存的会话可以继续使用。

脚本调用原生功能时同时遵守 Pro 门槛和目标功能原有权限；例如 `RunNative("debug.invoke_function", ...)` 仍要求 SEDET，Pro 不会被提升成 Owner。UE 反射功能按 SECOMMAND 的 Pro 规则开放。客户端权限校验不能保证无法被修改过的客户端绕过，服务端独占的数据和服务还必须由服务端验证权限。本次限制不会修改网站或网络 API 的服务器规则。

类和函数目录仅是本次启动的内存快照，不写入磁盘。旧版本写入 IndexedDB 的 reflection 扫描条目会自动删除，插件、编辑文件、后台任务历史和 OpenClaw 历史保持各自原有保存规则。Actor 实例是当前世界的对象。切换 / 重置关卡后，应重新调用 GetPlayerPawn、Actor 或 Instances 获取实例，不要保存旧 Actor 的索引长期使用。



### 1.3 内置 UE 基础库：1517 个入口

目录依据本游戏的 UE 4.27 SDK 生成，保留先前的 52 个入口名称兼容已有代码。新增入口采用 所属类_原始函数名，例如 KismetSystemLibrary_LineTraceSingle、Character_Jump、PrimitiveComponent_AddForce；在代码提示中输入函数名片段即可找到。无需开启开发者模式或执行全量扫描。选择“UE 基础”后，可使用其下的功能分类选择框筛选以下子类。

| 功能分类 | 入口数 |
| --- | ---: |
| Actor | 106 |
| 玩家 | 11 |
| 世界与游戏 | 77 |
| 系统 | 150 |
| 场景组件 | 57 |
| 灯光 | 26 |
| 调试绘制 | 17 |
| 骨骼与动画 | 91 |
| 画面设置 | 70 |
| 角色移动 | 37 |
| 静态网格 | 6 |
| 控制器 | 21 |
| 碰撞与物理 | 122 |
| 伤害与投射物 | 9 |
| 射线与形状检测 | 32 |
| 摄像机 | 10 |
| 摄像机管理 | 25 |
| 输入 | 9 |
| 输入与按键 | 14 |
| 数学与空间 | 340 |
| 玩家控制器 | 54 |
| 玩家与 Character | 18 |
| 玩家与 Pawn | 25 |
| 移动组件 | 21 |
| 音频 | 32 |
| 音效 | 22 |
| 游戏模式 | 13 |
| 游戏状态 | 6 |
| 字符串 | 66 |
| 组件 | 22 |
| Pawn 移动 | 7 |

这份数量包含 1 个 SpawnActorClass 组合入口，其余均对应 SDK 的实际 UFunction。只纳入反射封送支持的签名，不把委托、潜伏异步、软引用等不支持的参数伪装成可执行积木。运行时仍会检查游戏是否已加载该类、目标对象类型、参数类型和函数索引，遇到不支持的真实反射布局会明确拒绝。游戏的联机权限、存档及关卡限制仍然生效。

常用示例：Actor / 组件位置和旋转、附着 / 分离、玩家索引、控制器 Possess、角色 Jump / Crouch、移动与发射、按键 / 鼠标输入、摄像机与视野、屏幕投影 / 反投影、力 / 冲量 / 物理模拟、碰撞通道、骨骼 / MorphTarget、声音、灯光、伤害、关卡 / 时间、画面设置、向量 / 四元数 / 变换 / 插值及字符串处理。

### 1.4 射线、形状检测与输出

射线和形状检测包括 Line / Sphere / Box / Capsule，每种有 Single / Multi，以及按通道、ByProfile、ForObjects 的变体；另外提供 Sphere / Box / Capsule / Component 的 OverlapActors / OverlapComponents。WorldContextObject 无需填写，由 DLL 在调用时取当前世界。

TraceChannel 是 SDK 枚举数值，默认 0；枚举候选显示 SDK 原始名称。具体通道名称在游戏项目里配置，不能把 TraceTypeQuery1 强行当成所有游戏通用的可见性通道。ForObjects 使用 ObjectTypes 枚举数组；ByProfile 使用游戏实际存在的 ProfileName。距离 / 半径使用 UE 单位（通常厘米），旋转用度数。ActorsToIgnore 接对象数组或其他积木返回的数组。

Single 的返回值通常是 {ReturnValue, OutHit, ...引用输出}；Multi 返回 {ReturnValue, OutHits, ...引用输出}。不要直接把整个结果对象当作命中 Actor：请取 hit.OutHit.Actor，或者遍历 hit.OutHits。DLL 会读取继承结构体的字段，因此 FVector_NetQuantize 也有 X / Y / Z。调用时的字符串使用 UE 分配器；结果中的字符串及嵌套数组在返回后统一释放。FHitResult 包含 bBlockingHit、Location、ImpactPoint、Normal、Distance、Actor、Component 等字段；失效弱引用为 null。

以下示例从玩家位置向 X 正方向检测 1,000 个 UE 单位，并忽略玩家本人。

```secmd
let pawn = GetPlayerPawn(PlayerIndex=0);
let start = GetActorLocation(Target=pawn);
let end = Vector(start.X + 1000, start.Y, start.Z);
let hit = KismetSystemLibrary_LineTraceSingle(
  Start=start, End=end, ActorsToIgnore=[pawn],
  TraceChannel=0, bTraceComplex=false, bIgnoreSelf=true
);
if (hit.ReturnValue && hit.OutHit.bBlockingHit) {
  Print(hit.OutHit.Actor);
  Print(hit.OutHit.ImpactPoint);
}
```

完整参数、TraceColor / TraceHitColor / DrawTime 和输出字段可在悬浮说明或函数参考查阅。未填写的内置参数使用目录里公开的初值（例如空数组、false、零向量）；这些是编辑器的初值，不保证是游戏蓝图自定义默认值。执行前按目的检查碰撞通道、半径、速度和对象。

在积木里先接玩家与坐标，坐标返回值接 Trace 的 Start，向量积木接 End，数组积木接 ActorsToIgnore。需要读取 OutHit 时，连接“属性 / 下标”积木，键填写 OutHit；再连接另一个属性积木，键填 Actor / ImpactPoint。键只是字段名称，不需要编写表达式。

### 1.4.1 一键检测 Actor 前方目标

`DetectActorInFront` 是一个高层查询函数，内部依次读取 `Target` 的位置和前方向，再调用 `LineTraceSingle`。不需要手动创建 Start / End，也不会要求填写 WorldContextObject：

```secmd
let sight = DetectActorInFront(Target=GetPlayerPawn(PlayerIndex=0), Distance=1000);
if (sight.Hit) {
  Print(sight.HitActor);
  Print(sight.HitDistance);
}
```

参数是 `Target`、`Distance`（默认 1000）、`TraceChannel`（默认 0）、`bTraceComplex`（默认 false）、`bIgnoreSelf`（默认 true）和 `ActorsToIgnore`（默认空数组）。返回对象包含 `HitActor`、`HitDistance`、`Hit` 和完整 `HitResult`。没有命中时 `HitActor` 为 null，`Hit` 为 false，距离为 0。积木中四个返回值分别有独立圆形引脚；`HitResult` 还能继续接“属性 / 下标”读取 `Actor`、`Distance`、`ImpactPoint` 等字段。

### 1.5 玩家、组件和实例目标

GetPlayerPawn / GetPlayerCharacter / GetPlayerController 的 PlayerIndex 默认为 0。Character 的函数需要 Character 实例；Pawn 的函数接受 Pawn 实例。组件函数的 Target 需要组件，不能传拥有组件的 Actor。可通过 Actor 的 GetComponentByClass、组件返回接口或 GetProperty 获取实际组件。角色移动、根组件等实例会随关卡切换而改变，应在执行时重新获取。

```secmd
let character = GetPlayerCharacter(PlayerIndex=0);
Character_Jump(Target=character);
```

```secmd
let character = GetPlayerCharacter();
let movement = GetProperty(character, "CharacterMovement");
SetProperty(movement, "MaxWalkSpeed", 600);
```

普通实例调用的 Target 是调用对象；静态函数的同名参数仍然是 UE 原始参数，例如 KismetMathLibrary_VInterpTo 的 Target 表示目标向量。编辑器和 Hook 会保留这个参数，不会把它误当成调用对象。包含引用参数的函数按返回对象里的对应字段取得更新后的值。

## 2. 编辑器、文件和代码提示

顶部文件栏中的每个标签分别保留代码、画布、缩放、开发者开关、执行记录和插件设计器布局。一个文件运行时不影响另一个文件的源代码。运行前先停止本文件原来的运行实例。

| 操作 | 方法 |
| --- | --- |
| 保存当前文件 | 保存按钮或 Ctrl+S |
| 打开完整候选 | 代码模式 Ctrl+空格 |
| 选择候选 | 上 / 下，Enter 或 Tab 接受，Esc 关闭 |
| 查看签名 | 光标进入函数调用参数；当前参数会标记 |
| 查看函数说明 | 悬浮函数名、左侧积木或画布节点标题 |
| 撤销 / 重做 | 工具栏按钮 |
| 查看完整参考 | 文档按钮，在独立窗口打开 |
| 打开可读插件 | 打开 `.seplug`，有 ZIP 密码时输入密码 |

提示包含语言语法、可见作用域变量、函数参数、自定义函数、全部实际功能目录、扫描函数、属性名、类型、枚举和已知返回结构的成员。参数可以用命名形式；在参数位置会提示对应名称和可选值。新扫描完成后提示及文档参考一起刷新。

文件中的类型标注用于说明和编辑器提示，不应当作对 UE 内存写入的安全检查。实际参数是否合法由 DLL 的反射校验决定。

代码切到积木时只解析一次并保留原始语义：执行链按语句顺序排列，参数值按数据依赖放在消费节点左侧，分支和函数体分开布局，已有手动位置优先保留。结构体返回值会保留返回名称和字段描述符；因此 `hit.OutHit.Actor` 会显示为两级属性节点，而不是退化成无类型文本。切回代码时才生成规范化代码，属性字段使用点号，数组或动态键保留下标形式。转换遇到语法或引线错误会保留原代码和旧画布，不用半成品覆盖文件；修正后再次切换即可继续转换。转换过程不会自动执行游戏函数。

## 3. 手动连接蓝图积木

积木从左侧拖拽到画布。也可点击项目添加，但节点不会因此自动接入主流程。画布中只填写名称、数值、文本或选择项，嵌套函数及运算通过连接其他积木表达。

### 3.1 两种引脚

| 引脚 | 用途 | 连接方法 |
| --- | --- | --- |
| 绿色执行引脚 | 控制先后顺序、分支与循环体 | 从执行输出拖到下个节点的执行输入 |
| 蓝色返回 / 参数引脚 | 传递数值、对象、函数或结构体 | 从返回值拖到对应参数输入 |

已知函数的调用积木只显示每个参数的值 / 接线位置一次，不再要求重复输入函数名、参数名。标题悬浮仍显示完整签名、参数类型、枚举、结构体及真实 UE 函数名。自定义函数声明仍可以设置名称、参数和类型；通用未知函数调用保留选择函数和增加参数的能力。

开始节点的“主流程”是脚本入口。函数定义、If、循环和异常积木另有分支执行输出。分支内最后一个节点执行完后由语言结构返回外层流程，不要自己把线连回循环头；While / For 积木负责重复。

连接到多个输入的同一执行节点，其已执行的返回值会复用。依赖函数结果的节点需要放在提供结果节点之后，并位于结果可用的流程中；错误连接会提示“返回值节点尚未接入当前执行流程”。单独作为值连接的函数表达式在求值时执行。

### 3.2 断线、移动和缩放

- 从输出引脚按住鼠标拖到输入引脚，松开完成连接。
- 双击或右键引线断开；Alt+点击或右键引脚也可断开。
- 断线保留原节点，便于重新连接。
- 画布空白处按住鼠标左键拖出选择框，松开选择与框相交的多个积木。反向拖动及不同缩放倍率同样有效；Shift / Ctrl / Cmd 拖框追加选择，Ctrl / Shift / Cmd 点击积木切换选择。
- 拖动已选积木的标题会移动整组选中的积木；中键或画布空白处右键拖动平移。Esc 取消正在拖出的选择框。
- 缩放滑块或 Ctrl+滚轮调整大小；整理节点重新排列位置。
- 画布获得焦点后按 Del / Delete / Backspace 一次删除所有选中的积木及关联引线；开始节点保留。输入框内的 Delete / Backspace 仍编辑文字。Ctrl / Cmd+A 选中画布全部可见积木，撤销可一次恢复整组删除或移动。
- 画布中选中单个或多个积木后，Ctrl+C / Ctrl+V（macOS 对应 Cmd）复制、粘贴；跨文件标签页也可粘贴。节点内参数和所选组内部引线一起复制，未选中节点的外部引线不复制，副本不会自动接入主流程。粘贴可整组撤销 / 重做；参数输入框内仍使用原生文字复制粘贴。系统剪贴板不可用时可在当前编辑器内复制粘贴。复制函数入口会为重名函数添加 _Copy 后缀，变量声明仍保留原名，需按逻辑调整作用域。
- 已连接实际引线的两端引脚显示实心；断开后恢复空心。直接填写在参数行的默认值没有引线，保持空心。
- 执行线或参数线不能形成环。需要循环时使用循环积木。

已知函数积木直接展示实际参数，不重复显示参数名输入框。对象积木的字段、动态函数的命名参数也直接在参数行展示；需要改名时点击该行的字段名 / 参数名，Enter 或失去焦点保存，Esc 取消。数组、运算、条件及其他输入继续按对应参数展示；运算类型、变量声明和自定义函数定义保留必要的名称与类型控件。

### 3.3 示例：输出玩家坐标（无需扫描）

1. 拖入“获取玩家 Pawn”“获取 Actor 坐标”“Print”。
2. Pawn 的 PlayerIndex 填 0。
3. 开始 / 主流程接 Pawn 的执行输入；Pawn 的继续接坐标节点执行输入；坐标的继续接 Print。
4. Pawn 的返回值接坐标节点的 Target；坐标的返回值接 Print 的 Value。
5. 运行，执行记录应显示含 X、Y、Z 的对象。
6. 切到代码模式，检查等价代码；保存后重开仍保留手动接线。

等价代码如下，蓝图生成时可多出保存共享返回值的临时变量：

```secmd
let pawn = GetPlayerPawn(PlayerIndex=0);
let location = GetActorLocation(Target=pawn);
Print(location);
```

### 3.4 示例：玩家上移 50

1. 先按上个示例获得 Pawn 和坐标。
2. 拖入“属性 / 下标”，对象接坐标返回值，键填 Z。
3. 拖入“运算”，选择 +，左边接 Z，右边填 50。
4. 用另外两个“属性 / 下标”读取 X 和 Y，再拖入 Vector，分别接 X、Y、Z。
5. 拖入“设置 Actor 坐标”，Target 接 Pawn，NewLocation 接 Vector；bSweep 填 false，bTeleport 填 true。
6. 坐标节点继续接设置坐标节点；有输出需求再接 Print。

SetActorLocation 会同时返回成功值与碰撞输出，所以它的返回结果不是一个裸布尔值。读取 ReturnValue 可检查是否成功。

```secmd
let pawn = GetPlayerPawn(0);
let p = GetActorLocation(pawn);
let result = SetActorLocation(pawn, Vector(p.X, p.Y, p.Z + 50));
Print(result.ReturnValue);
```

### 3.5 分支与循环接法

If 的条件输入接比较运算返回值，“成立”“否则”各自接一条分支；If 的“继续”接分支结束后要执行的节点。While 的条件输入接布尔值或判断表达式，“循环体”接需要重复的流程，循环尾不连回头部。

持续轮询时在循环体加 Sleep，Seconds 使用秒。按停止会取消循环并清理该运行实例的 Hook。循环不是在游戏线程里阻塞等待，但高频游戏命令仍会增加游戏工作量。

### 3.6 自定义函数与回调接法

拖入“自定义函数”，填写函数名和返回类型，使用“+ 参数”增加参数，分别填写参数名与类型；“默认值”为参数增加默认值输入。函数体输出接函数内部流程，Return 的值输入接返回结果。

函数定义需要接入主流程，使生成代码包含声明。左侧“当前文件函数”会自动出现调用积木，其参数和默认值与定义一致。调用节点中勾选“默认”代表使用函数内部默认表达式；连接参数返回值后改为显式传参。

作为 Hook 的 Callback 时，使用“读取变量”选择定义好的函数名；匿名回调可以使用“回调函数”积木，设置 event 参数并连接它的函数体。不要在文本参数里写一段回调源码。

## 4. 对象、类、软路径与结构体

### 4.1 Actor 对象与 Actor 类

| 名称 | 表示什么 | 常见用途 |
| --- | --- | --- |
| UClass / ActorClass | 类蓝图、实例所属类型 | SpawnActorClass、Instances |
| Actor / UObject | 已生成的实际对象 | Target、Owner、变量读取与修改 |
| 类软路径 | 如 `/Game/Entity/Example.Example_C` | Class 解析已加载类；Actor 查找实例 |
| 对象完整名 | 如 `BP_Example_C /Game/Maps/Map.Map:PersistentLevel.BP_Example_C_0` | 精确指定某个对象 |

`Example` 只是路径示例，要替换为实际游戏类。Class 返回类描述对象；Actor / Instances 返回包含 object_index、full_name、class_full_name 等字段的实例描述。UE 对象返回值也可能是完整名称字符串，两种形式均可继续传入对象参数。

Actor(类) 返回当前世界中第一个合适实例；同类有多个实例时用 Instances 枚举后选择，或填写确切对象完整名。基础 Actor 函数的 Target 必须提供；软路径形式会由 DLL 查找匹配实例，而不是生成一个新对象。

```secmd
let type = Class("/Game/Entity/Example.Example_C");
let actors = Instances(type);
foreach (actor in actors) {
  Print(actor.full_name);
}
```

类选择辅助只显示已保存扫描中的 Actor 类；它不会替用户创建类或加载未加载的资产。扫描类积木无参数，执行时按完整名称解析当前 UClass。

### 4.2 FVector、FRotator、FQuat、FTransform

| 构造函数 | 参数 | 单位 / 返回字段 |
| --- | --- | --- |
| Vector | X, Y, Z，默认 0 | UE 世界距离一般为厘米 |
| Rotator | Pitch, Yaw, Roll，默认 0 | 角度，单位度 |
| Quat | X, Y, Z 默认 0，W 默认 1 | 单位四元数 |
| Transform | Location、Rotation、Scale | Translation、Rotation、Scale3D |

Transform 接受 Rotator 或 Quat；Rotator 自动转换成 FTransform 实际需要的四元数。Scale 默认 Vector(1,1,1)。不能把 `{Pitch,Yaw,Roll}` 直接作为原始 FTransform.Rotation 写入。

```secmd
let transform = Transform(
  Location=Vector(100, 0, 50),
  Rotation=Rotator(Yaw=90),
  Scale=Vector(1, 1, 1)
);
Print(transform);
```

生成 Actor 等已知函数的结构体默认值现在直接在函数节点内编辑。位置、缩放的 X / Y / Z 三个数值同排；FRotator 的 Pitch / Yaw / Roll 同排。各分量保留独立输入引脚，连接其中一个分量后仍可合并显示，其余分量继续填写数值；已连接分量显示实心引脚。

FTransform.Rotation 的单位四元数默认显示三轴角度（度）：X=Roll、Y=Pitch、Z=Yaw，按 UE4.27 的换算写回真实 X/Y/Z/W；单纯打开或切换显示不会改写旋转。点击“四元数引脚”可编辑 / 连接原始分量；原始四元数含计算连接、共享值或不是单位四元数时，保留原始字段显示，不丢弃 W。位置默认 0、缩放默认 1。

每个结构体的“独立节点 / 合并到节点”只改变显示方式，保留已有分量引线和值，并随 secmd / 可读插件源码中的图形化状态保存。结构体被多个节点共享时保留独立积木；其他函数返回的结构体继续通过引线连接。整条结构体引线断开后，可用“设置结构体”创建该参数的默认值，原独立节点仍可重新连接。节点内参数支持撤销、重做、代码往返和保存，数值输入拒绝空值与非有限数。

结构体参数也可以在积木中连接构造函数，或者拖入“对象”积木增加字段，再用各字段输入接值。运行时反射参数会显示实际字段、嵌套结构和数组信息。

### 4.3 世界上下文自动填充

UE 函数的 WorldContextObject、__WorldContext、WorldContext、GetWorldContentObject 参数自动使用当前游戏世界。不需要给用户填写，也不显示为扫描函数的输入引脚。World() 用于脚本确实要读取世界对象时，不是每次调用 UE 前必须做的步骤。

## 5. 常用 UE 操作

### 5.1 玩家与世界

GetPlayerPawn、GetPlayerCharacter、GetPlayerController 的 PlayerIndex 默认 0。菜单或尚未生成玩家时可能返回 null。联机索引按 UE 的 GameplayStatics 语义，不等价于所有 SEMOD 页面自己的玩家选择编号。

GetCurrentLevelName 默认去除流送前缀。GetGameMode 在客户端可能为 null；GetGameState、GetTimeSeconds、GetRealTimeSeconds、IsGamePaused 等直接获取当前世界状态。

```secmd
Print(GetCurrentLevelName());
let pawn = GetPlayerPawn(0);
if (pawn != null) {
  Print(GetActorLocation(pawn));
}
```

### 5.2 移动与传送

SetActorLocation 的 NewLocation 为 FVector，bSweep 默认 false，bTeleport 默认 true。TeleportActor 使用 DestLocation 与 DestRotation，并返回是否传送成功。SetActorRotation 使用 NewRotation 和 bTeleportPhysics。精确参数可在函数参考中展开查看。

```secmd
let pawn = GetPlayerPawn(0);
let position = GetActorLocation(pawn);
let rotation = GetActorRotation(pawn);
Print(TeleportActor(pawn, Vector(position.X, position.Y, position.Z + 50), rotation));
```

### 5.3 生成与销毁

SpawnActorClass 执行 UE 的开始延迟生成、完成生成两个步骤，返回生成 Actor 的完整名称。ActorClass 必须是已加载且可生成的 Actor 类，SpawnTransform 默认单位变换；Owner 默认 null。碰撞处理默认 1（AlwaysSpawn），可以在积木选项或参考里查看枚举。

```secmd
let type = Class("/Game/Entity/Example.Example_C");
let pawn = GetPlayerPawn(0);
let position = GetActorLocation(pawn);
let actor = SpawnActorClass(
  ActorClass=type,
  SpawnTransform=Transform(Vector(position.X + 150, position.Y, position.Z)),
  Owner=null
);
Print(actor);
```

直接使用 BeginDeferredActorSpawnFromClass / FinishSpawningActor 时，它们可能返回含 ReturnValue 和 SpawnTransform 的输出包；要先取 ReturnValue 再作为 Finish 的 Actor 参数。没有完成生成的对象不能当作正常 Actor 使用。初学者使用 SpawnActorClass。

DestroyActor(Target) 调用 K2_DestroyActor；返回值为空，不代表一个“销毁数量”。执行权限、生成 / 销毁的联网同步和蓝图构造开销由游戏决定。

### 5.4 碰撞、隐藏、Tick 和寿命

| 操作 | 常用输入 |
| --- | --- |
| SetActorHiddenInGame | Target、bNewHidden |
| SetActorEnableCollision | Target、bNewActorEnableCollision |
| SetActorScale3D | Target、NewScale3D |
| SetActorTickEnabled | Target、bEnabled |
| SetActorTickInterval | Target、TickInterval |
| SetActorLifeSpan | Target、InLifespan，单位秒 |
| SetActorOwner | Target、NewOwner |
| ActorHasTag | Target、Tag |

参数名以当前函数参考为准。隐藏不等于销毁；关闭 Tick 不一定停止蓝图计时器；SetActorLifeSpan 为 0 表示取消寿命倒计时。这些操作会改变目标对象的游戏行为。

### 5.5 控制台与有效性

```secmd
ExecuteConsoleCommand(Command="stat fps");
Print(IsValid(Object=GetPlayerPawn(0)));
```

ExecuteConsoleCommand 的 SpecificPlayer 默认 null，WorldContext 自动填充。游戏可能禁用某些控制台命令。IsValid 查询对象状态，不会保证下一帧对象还存在；循环中仍需重新获取对象并处理调用失败。

## 6. 扫描函数与扫描变量的实际使用

### 6.1 完整参数与命名调用

扫描函数名称形如 `Functions_Actor_K2_GetActorLocation`，由 DLL 返回的 call_name 决定。不要自行推测蓝图生成函数的名称；在目录里搜索、拖入，或用代码提示选择。

不同包可能包含同名类和函数。发生短名冲突时，后面的目录项自动添加 `__2` 等后缀，保留全部结果；所属类和完整名称用于区分，重新打开同一快照时名称保持一致。

普通实例函数有 Target；静态函数没有 Target。参数名保留 UE 的原名，例如 bSweep；输入 / 引用输入对应输入引脚，输出 / 返回对应结果信息。枚举列出实际名称与数值；结构体列出实际字段。

通用 UE 入口支持扫描目录名称、基础入口名称或确切的反射完整名：

```secmd
let pawn = GetPlayerPawn(0);
let p = UE(
  Function="Function Engine.Actor.K2_GetActorLocation",
  Target=pawn,
  Args={}
);
Print(p);
```

Args 的键必须是 UE 参数原名，世界上下文可以省略。函数未扫描时，提供完整名称会按需读取该函数的元数据，不启动全量扫描。

### 6.2 ReturnValue、out 与 ref

只有返回值时，函数直接返回数值、字符串、对象名或结构体。存在输出参数时，返回一个对象：ReturnValue 为函数返回值，其他键为原输出参数名。没有函数返回值但有 out 时，ReturnValue 可能是 null。

```secmd
let pawn = GetPlayerPawn(0);
let p = GetActorLocation(pawn);
let result = SetActorLocation(pawn, p, bSweep=false, bTeleport=true);
Print(result.ReturnValue);
Print(result.SweepHitResult);
```

inout 参数既要输入，也可能出现在输出包里。蓝图通过“属性 / 下标”积木读取 ReturnValue 或输出键，不要把整个输出包直接接到需要 Actor、布尔或数值的参数上。

FHitResult 中的弱对象引用会先校验 UE 对象序号，过期对象返回 null，不会把已回收的对象索引误当成原对象。弱引用参数的非空输入要求引擎已分配有效序号，否则拒绝写入；持久弱引用变量保持只读。

### 6.3 变量读取与设置

扫描变量分类按反射的 readable / writable 能力生成“读取”与“设置”积木，标题同时显示所属类和变量名。继承字段按声明类去重；只读或当前 DLL 不支持持久写入的变量不会产生设置积木。

读取节点的 Target 接实例，返回该变量的值。设置节点的 Target 接实例，Value 接新值；变量的类型、偏移、标志和继承信息可在悬浮信息中查看。通用入口也可使用：

```secmd
let actor = Actor("/Game/Entity/Example.Example_C");
let health = GetProperty(actor, "Health");
Print(health);
SetProperty(actor, "Health", 100);
```

Health 是示例，不保证任意游戏类存在。通用 GetProperty / SetProperty 使用带 class_full_name 的对象描述；已扫描的专用变量积木知道声明类，也支持对象完整名称或软路径。变量设置始终经过 DLL 检查，不按偏移直接乱写内存。

## 7. 语言语法与运算

### 7.1 声明、字面值与注释

```secmd
let count:int = 4;
const interval = 0.5;
var title:string = "example";
let items = [1, 2, 3];
let data = {name: title, enabled: true, position: Vector(1, 2, 3)};
count += 2;
Print(data.position.Z);
// 单行注释
# 另一种单行注释
/* 多行注释 */
```

let / var 声明可赋值变量，const 禁止重新赋值。支持 null、布尔、十进制、十六进制、二进制、科学记数和单 / 双引号字符串；数组从下标 0 开始。语句使用分号，代码块使用花括号。

### 7.2 运算符

| 类型 | 运算 |
| --- | --- |
| 算术 | +、-、*、/、%、** |
| 比较 | ==、!=、===、!==、<、>、<=、>= |
| 逻辑 | && / and、|| / or、! / not |
| 空值选择 | ??，左值为 null / 未定义时取右值 |
| 位运算 | &、\|、^、~、<<、>>、>>> |
| 赋值 | =、+=、-=、*=、/=、%=、**= |
| 递增递减 | ++、--，前缀或后缀 |
| 其他 | 条件 ? 成立 : 否则、typeof、in |

使用括号表达需要的优先级。&& / || 会短路；条件表达式只计算被选中的分支。数组和对象可用 `value[index]`，对象也可用 `value.name`；保留的原型键不能访问。

```secmd
let x = 2;
x **= 3;
let result = x > 4 ? "large" : "small";
Print(result);
Print(null ?? "fallback");
```

### 7.3 If、Switch 与循环

```secmd
let total = 0;
for (let i = 0; i < 5; i++) {
  if (i == 2) continue;
  total += i;
}
switch (total) {
  case 8: Print("eight"); break;
  default: Print(total); break;
}
let rounds = 0;
while (rounds < 3) {
  rounds++;
  Sleep(0.1);
}
do {
  rounds--;
} while (rounds > 0);
return total;
```

foreach / for-of 遍历元素，for-in 遍历对象键。break 退出当前循环或 Switch，continue 进入循环下一轮。不要用普通引线构造循环。

```secmd
foreach (value in [10, 20, 30]) {
  Print(value);
}
for (let key in {name:"test", count:2}) {
  Print(key);
}
```

### 7.4 自定义函数、默认参数和返回值

```secmd
def Offset(a:number, b:number=a+1)->number {
  return a + b;
}
Print(Offset(3));
Print(Offset(b=10, a=2));
```

支持 def、function、fn 声明函数；参数可声明类型、默认表达式；可按位置或按名称传参。默认表达式在函数内求值，因此可引用前面的参数。return 结束函数；脚本顶层 return 结束本次运行并显示返回值。

```secmd
def Factorial(n:int)->int {
  if (n <= 1) return 1;
  return n * Factorial(n - 1);
}
Print(Factorial(5));
let doubled = [1, 2, 3].map(function(value) {
  return value * 2;
});
Print(doubled);
```

函数调用自动等待结果，可以把另一个函数的结果直接作为参数，不需要写 await。数组的 map、filter、reduce、find、some、every 支持语言回调并等待每次回调。

### 7.5 异常处理

```secmd
try {
  throw "example failure";
} catch (error) {
  Print(error);
} finally {
  Print("cleanup finished");
}
```

DLL 校验或游戏状态导致的调用失败会抛出错误，可捕获后重试。持续任务中重试之间应 Sleep；不要在失败循环里立即重复扫描 / 调用。

### 7.6 常用语言库

Print 写执行记录，Sleep 单位秒，Now 是 Unix 毫秒时间，Random 返回 0 到 1 的随机数。Length、Keys、Values 处理集合；String、Number、Bool 做转换；ParseJSON 与 JSON 做解析和序列化。

Abs、Min、Max、Floor、Ceil、Round、Sqrt、Pow、Sin、Cos、Tan、Atan2、Log、Exp 为数学函数。三角函数输入是弧度，与 Rotator 的度不同。

```secmd
let data = ParseJSON("{\"value\":4}");
Print(Sqrt(data.value));
Print(JSON({time:Now(), value:Pow(2, 3)}));
```

## 8. SEMOD 功能调用

SEMOD 功能积木按原生功能表与实际页面控件建立。Player 对应 SEMOD 的玩家选择参数，开关功能还有 enabled。数值框、文本框、复选框、下拉框作为输入；选项映射到原生命令需要的值 / 索引。

推荐从目录拖入具体功能，查看悬浮信息中的原生命令、参数和选项；不要从控件中文名猜内部命令。通用入口可以把命令和参数分开：

```secmd
RunNative("native.feature.WBP_PlayerOPT.Button_7", Player=0);
```

该示例是一个实际存在的命令，执行会影响游戏。具体含义应以对应目录说明为准。RunNative 的 Params 可传对象，也允许命名控件参数；原生游戏权限、以及联机主机要求仍适用。

## 9. Hook：注册、回调、拦截与卸载

Hook(Class, Function, Callback, Block) 返回 hook_id。Class 用类完整名、类软路径或 Class 返回对象；Function 用该类的实际函数名。Block 默认 false；Callback 可为自定义函数或匿名回调。

```secmd
def BeforeDestroy(event) {
  Print(event.object.full_name);
  Print(event.function_full_name);
  return {block:true};
}
let hookId = Hook(
  Class="Class Engine.Actor",
  Function="K2_DestroyActor",
  Callback=BeforeDestroy,
  Block=false
);
Sleep(5);
Unhook(Id=hookId);
```

这个示例拦截 Actor 销毁，运行时会影响游戏，建议按具体类与条件缩小范围。注册的目标包含实例所属派生类，可通过 event.object 判断具体对象。

### 9.1 回调字段与返回决定

| 字段 | 含义 |
| --- | --- |
| event.hook_id | 本次命中的注册 ID |
| event.object.object_index | 调用对象索引，作为当次信息 |
| event.object.full_name | 调用对象完整名 |
| event.object.class_index / class_full_name | 调用对象所属类 |
| event.function_name | 函数短名 |
| event.function_full_name | 函数完整反射名 |
| event.params | 当次可序列化的参数 |

返回 true 或 `{block:true}` 拦截当次调用，返回 false / null 允许调用。该接口是拦截决定，不应假定返回任意字段就能改写函数所有参数或返回值。

### 9.2 使用限制

`Hook` 可对当前反射函数调用作同步拦截；不保证拦截任意 C++ 普通函数。回调仅允许事件参数与受支持的纯计算，不允许 Sleep、异步等待、无限循环或再次注册 Hook。捕获值为注册时的快照。

需要查询或修改游戏对象时使用 `HookAsync`，但其返回值不能拦截已经发生的调用。`Unhook(Id)` 卸载指定 Hook；停止脚本或卸载插件也会释放其 Hook。

## 10. 插件设计器、绑定和加载

插件设计器复用当前标签的代码和布局；预览为独立窗口，可模拟加载测试。模拟插件不会进入正常持久加载列表。普通加载 / 下载并加载的插件持久保存，之后启动 SEMOD 会重新加载。

### 10.1 函数、变量和控件绑定

全局变量保存插件状态；控件的 bind 读写变量，getter 调用函数获取显示值。下拉 / 列表用 items_bind 或 items_getter 提供数组，用 selected_bind 或 selected_getter 提供当前索引。回调按控件事件调用函数。

```secmd
let count:int = 0;
let names = ["First", "Second"];
let selected:int = 0;
def Increment() {
  count++;
}
def ReadCount() {
  return String(count);
}
def SelectionChanged(value, index) {
  selected = index;
  Print(names[selected]);
}
def OnLoaded() {
  Print("plugin ready");
}
```

按钮 callback 绑定 Increment；文本 getter 绑定 ReadCount；列表 items_bind 绑定 names、selected_bind 绑定 selected、callback 绑定 SelectionChanged。文本 / 数值控件的 change 回调可接收 value；列表 / 下拉额外有 index，索引从 0 开始。

当前自动生命周期入口是 OnLoaded 和 Tick。Tick 约每 16 毫秒调度，上一轮未完成时跳过，不能当作确定的游戏帧时钟。没有在当前运行器中实现的其他生命周期名不会自动触发。

```secmd
let elapsed = 0;
def Tick() {
  elapsed += 1;
}
```

getter 会被刷新机制调用，应返回值且尽量避免昂贵副作用。布局预览只验证控件与绑定；若测试代码调用真实游戏命令，其效果仍会作用于连接的游戏。

### 10.2 打包与保护

`.seplug` 为插件包。可读插件能在编辑器打开代码及原布局；启用“不可读”后保护源码，只供 SEMOD 执行，无法在代码编辑器恢复源码。ZIP 密码是另一层选项，和源码保护独立。

每个代码标签保存自己的设计器状态。代码 / 积木保存逻辑共用源码，可读插件打包也保留蓝图注释；用户手动改了代码主体时，以新的代码为准，不使用旧图覆盖新代码。

## 11. OpenClaw 与后台任务

OpenClaw 使用相同函数目录、反射对象获取和执行器。它可以检索相关函数、生成程序、执行并读取结果，再修正失败步骤。基础 UE 可直接检索，不需要先扫描；游戏专有函数从已保存的扫描目录获取。

每次操作按时间线展开显示：目标、目录加载、当前游戏状态、模型请求 / 响应、行动说明、检索结果、生成代码、语法校验、函数与原生调用的参数 / 返回值、错误、修正、停止及完成。步骤含状态、时间与耗时；这表示可检查的操作过程，不是模型内部隐藏推理。

用户明确要求持续循环时，Agent 可生成 SECOMMAND 并加入后台任务列表；任务名称来自 Agent。可查看任务源码与日志、状态，并终止任务。运行中的后台任务属于当前 UI 会话，历史被保存不表示关闭 UI 后还在执行。

循环任务需要 Sleep，重新进入关卡后重新获取 Actor：

```secmd
while (true) {
  try {
    let pawn = GetPlayerPawn(0);
    if (pawn != null) Print(GetActorLocation(pawn));
  } catch (error) {
    Print(error);
  }
  Sleep(1);
}
```

官方账号 / 密码 API 和自定义 OpenAI / Anthropic API 在 OpenClaw 设置中配置。API 请求失败和游戏函数失败是不同步骤，会分别记录。游戏效果应按执行结果与实际状态验证，模型完成回答本身不是效果验证。

## 12. 故障排查与函数参考使用

| 现象 | 检查 / 处理 |
| --- | --- |
| 基础 UE 没看见 | 选择“UE 基础”，清空搜索，展开分类 |
| 扫描成功但找不到 | 选择“游戏类（扫描结果）”，展开独立游戏类模块，按游戏类筛选或搜索；可一键全部显示 |
| 显示已有未完成扫描 | 查看上次停止原因；“继续未完成扫描”续扫，或点击“扫描”确认从头重新扫描 |
| 旧界面扫描后显示 undefined | 旧版本丢失了 Tauri 的字符串错误。完整安装当前补丁后查看具体错误；不要混用根目录和 release 目录的旧 EXE |
| 点击扫描提示其他窗口正在扫描 | 在另一窗口停止 / 完成扫描后重试；同一窗口可确认停止并重扫 |
| 关闭再开后没结果 | 结果只属于当前 SEMOD 进程；完整重启后要重扫。首次未完成扫描可在同一进程内继续 |
| class_not_loaded | 当前类未加载，确认完整类名及路径，进入需要的关卡 |
| function_not_loaded | 检查函数完整名和所属类；资产在当前世界可能未加载 |
| function_target_not_found | 对象已销毁 / 换图，重新获取 Actor，检查 Target 类型 |
| function_argument_missing | 核对真实参数名，尤其必须填写的引用输入 |
| function_argument_invalid | 检查对象和类是否混用，结构体字段 / 枚举值是否正确 |
| 参数类型 unsupported | 目录记录包含 DLL 当前不支持的类型；查看反射信息 |
| 读取 / 设置变量失败 | 检查目标类、属性名、readonly / writable、数组范围 |
| 蓝图没执行 | 开始主流程是否接到执行节点，是否只连了值线 |
| 返回值还不可用 | 先接入产生结果的执行节点，再接使用结果的节点 |
| 接线循环报错 | 使用 While / For 积木，不把线连回原节点 |
| Hook 预算错误 | 缩短回调；不要等待或大范围扫描 |
| 新代码切图后旧节点不见 | 修改主体后旧图失效，以新代码导入画布 |
| 模型循环重试 | 查看详细失败步骤，修正 API 设置或游戏状态，再运行 |

文档顶部搜索用于教程正文，Enter 到下一处，Shift+Enter 到上一处。左侧目录可以直接跳到章节。下方“当前版本完整函数参考”有独立搜索和分类，展开项目查看全部签名、参数字段与反射信息；扫描在其他窗口完成后这里自动更新。

完整参考不会执行函数，也不会触发游戏扫描。它会显示所有当前执行目录项，包括 SEMOD 功能、语言库、无需扫描的 UE 基础、保存的扫描函数、变量和类。具体游戏蓝图的参数以这份动态参考为准。


### 生成 Actor 的类选择与 GameplayTask 区别

“生成 Actor”（SpawnActorClass）的 ActorClass 可以填写扫描下拉提供的完整类名、/Game/Entity/... 的类软路径，或连接 Class / 扫描类积木。DLL 保留扫描名称中的 Class / BlueprintGeneratedClass 前缀，解析资产软路径时选择对应的 _C 类；依旧要求这个类继承 Actor，且已经在游戏内加载。WorldContextObject 自动填入当前世界。

扫描列表中的 GameplayTasks.GameplayTask_SpawnActor.SpawnActor 是 UE 的 GameplayTask 工厂。Class_0 选择要生成的 Actor 类；TaskOwner 必须是实现 GameplayTaskOwnerInterface 的真实对象，可连接对象获取函数的返回值。接口由 DLL 校验并传递对象和原生接口地址，不能把任意 Actor 类当作 TaskOwner。null 接口可以传给 UE，但 UE 可能直接返回 null。该工厂返回 GameplayTask_SpawnActor 任务，需要遵循任务的激活 / BeginSpawningActor / FinishSpawningActor 生命周期；它的返回值并非生成后的 Actor。直接生成 Actor 使用 SpawnActorClass。

### 命名返回值和右侧引脚

每个执行积木的“继续”方形输出固定在右上角；分支出口仍在相应分支行。返回值以圆形引脚显示在右侧下方，每个引脚旁显示真实返回名称。射线检测等 UE 函数可以分别连接 ReturnValue、OutHit 等输出；“完整结果”圆形引脚保留返回值和所有 Out / InOut 字段，兼容旧脚本。

自定义函数使用对象返回多个命名结果，例如：

```secmd
def dimensions(width:float=2, height:float=3) {
  return {Area:width*height, Perimeter:2*(width+height)};
}
let result = dimensions(width=4, height=5);
Print(result.Area);
Print(result.Perimeter);
```

积木模式中，在“返回”积木点击“命名多返回值”，自动添加连接好的对象积木；点击字段名修改名称，填写字段值或接入其他积木，再用 + 添加更多字段。也可以自行连接对象积木。当前文件的函数调用积木会显示每个命名返回引脚，代码提示也会显示这些字段；参数、默认值与原有类型标注继续生效。对象内部的字段若本身是结构体 / 数组，整个字段作为一个结果输出，可再连接属性 / 下标积木访问。

同一个执行调用的多个输出会先保存本次调用结果，再分别取字段，所以执行流程接好后不会因连接多个输出而重复生成 Actor、重复射线或重复执行副作用。先接执行流程，再将返回值接到后续使用者；数据线不改变执行顺序。右键 / Alt 点击某个圆形输出只断开该输出的引线，其他返回字段的连接保留。Del / Backspace 删除选中积木或获得焦点的引线，输入控件中的这两个按键仍用于编辑。


## 执行上限、取消与 HookAsync

顶部“函数/秒”设置当前文件的游戏函数执行上限；默认 60，范围 0～100000 的整数，0 表示不限次数。设置按文件保存，更改在下次运行生效。插件使用 `manifest.json` 的 `calls_per_second`，可通过 `GetCallsPerSecond()` 查询。

点击停止取消后续调用并释放该脚本的 Hook；已经完成的游戏修改不会自动撤销。重型游戏函数可能耗时，批量操作应分批并保留停止条件。

`Hook` 的回调返回 true 或 `{block:true}` 可拦截当前调用，只允许事件字段和纯计算。`HookAsync(Class, Function, Callback, Block=false)` 返回 Hook ID，可在回调中使用完整语言和游戏函数，但回调返回值不能改变已经发生的调用；`Block=true` 可在注册时固定拦截。

```secmd
let id = HookAsync("Class Engine.Actor", "ReceiveBeginPlay", function(event) {
    Print(event.function_full_name);
    Print(UE("Function Engine.Actor.K2_GetActorLocation", event.object));
});
Sleep(10);
Unhook(id);
```

高频事件可能被省略，过大参数可能带 `event.params.__secmd_truncated=true`，不适合作为保证无遗漏的日志。避免在高频回调中扫描全图或大量输出。

## 纯函数积木与按需求值

UE 反射标记 `BlueprintPure`（函数标志 `0x10000000`）的函数只显示参数输入和右下方命名返回引脚，没有顶部执行输入 / 继续输出。无需接执行线，把返回值接到需要它的函数参数、变量初始值、条件或运算积木即可。读取类 / 变量、World / Class / Actor / Instances / DefaultObject / GetProperty、结构体构造、类型转换和数学计算同样采用这个规则。内置 UE 基础目录携带 SDK 的真实函数标志；扫描结果携带 DLL 实时反射标志。

未标记纯函数的原生获取 / 查询 API 只有在返回信息、没有 InOut / 潜在动作参数、没有 RPC / 事件标志且没有变更操作时才采用此规则。未标记的游戏蓝图函数、自定义函数、生成 / 销毁 / 设置 / Hook / 资源加载等操作保留执行引脚。函数值的动态调用也保留执行引脚；不会因为名字中有 Get 就把任意蓝图逻辑当作纯函数。悬浮函数或返回引脚可查看是否为纯函数和真实参数信息。

例如：拖入“获取玩家 Pawn”、填写 PlayerIndex=0；把返回值连到“获取 Actor 坐标”的 Target；把坐标返回值连到 Print 的 Value；只需把“开始”执行线连到 Print。执行 Print 时才会依次获取玩家、坐标，再输出。没被使用的纯积木不会运行，短路条件中不需要的分支也不会运行。

同一个纯调用的多个返回值连接到同一个节点时使用本次结果；下一次循环或条件判断会重新查询。

如果需要“先读取一次，再修改对象，再使用之前的结果”，可用“求值 / 保存本次结果”积木：参数接纯函数的完整结果，执行线接入该求值积木，再把它的返回值接给后续使用者；也可以声明变量保存结果。旧文件中已经接入执行链的纯函数会自动迁移为这种独立求值积木，纯函数本身仍只有数据引脚，原执行顺序和命名返回值连接继续保留。单独写出的代码语句 `GetActorLocation(...)` 同样保留显式求值步骤。

## 进入编辑器前恢复游戏类目录

游戏类扫描目录仍只保留在本次 SEMOD 进程中，重启程序后不会沿用旧游戏对象索引。自动保存的 secmd / 可读 seplug 编辑会话会记录扫描依赖；旧代码的扫描函数名、类 / 变量名，以及图中未接线的扫描积木也会参与检测。

重启后，SECOMMAND 的预创建隐藏窗口不读取这些文件或启动扫描。真正打开 SECOMMAND 时依次检查游戏连接、加载基础目录、恢复所需游戏类扫描，最后恢复所有文件标签、积木引线和插件设计器布局。已经有本次进程完整目录时直接复用；同窗口正在扫描时等待完成，不重复发起扫描。没有扫描依赖的代码可直接恢复。

扫描期间禁止编辑和保存。断开 DLL、取消扫描或权限失败时不加载积木，也不覆盖原自动保存内容；状态栏会显示失败原因。连接游戏后点击“扫描”或再次打开窗口可重试，成功后才恢复原会话。手动打开依赖扫描目录的 secmd / 可读 seplug 也遵循先扫描、后建立积木模型的顺序。编辑器恢复成功后，手动重新扫描仍弹出确认对话框，“继续未完成扫描”仍可续扫。


## 函数与回调的独立入口

“自定义函数”是函数定义入口，直接拖入画布即可。它没有左侧执行输入，也没有用来串接主流程的“继续”出口。右上方唯一的方形引脚进入函数体，把该引脚接到函数体的第一个操作，再依次接后续操作和“返回”即可。定义自动导出到代码、在所属作用域注册，无需从“开始 / 主流程”接入定义。

“开始 / 主流程”同样只在右上方显示流程入口。回调函数也是独立入口，右上角进入回调体；右下方的“回调函数”圆形引脚输出可传给 Hook / HookAsync 等操作的函数值。把回调值交给需要它的操作，由该操作在事件发生时调用回调，定义本身不会运行函数体。

函数 / 回调入口的每个参数在右侧显示同名圆形输出引脚，表示本次调用传入的值。将这些引脚连到函数体中的计算、条件、函数参数或“返回”；不必额外写读取参数的代码。参数的名字、类型和默认值仍可配置，默认值的可选数据输入位于入口右侧，不出现左侧执行入口。重命名参数会更新它的已连接引线；删除参数会断开对应输出，避免残留无效参数线。入口参数仅供对应函数体、默认值和内部闭包使用，不能连接到主流程当作一个全局值。

例如拖入自定义函数，将名字改为 Pair，添加 Amount 参数；从右上角接到“返回”，返回值连接包含 Left / Right 的对象；把 Amount 圆形引脚接到 Left 字段，再将 Right 接到一个计算积木。函数定义自动出现在“当前文件函数”列表。从列表拖入 Pair 得到的是“函数调用”积木，此积木保留正常执行输入和继续输出，并展示函数参数与命名返回值。主流程应该连接这个调用积木，定义入口只连接函数体。

插件的 OnLoaded / Tick / OnWorldChanged 和用户绑定函数也按名称从独立定义调用；定义无需接在主流程中。代码中的嵌套函数或分支内定义保留原来的作用域，不会提升成全局函数。

旧文件会自动移除定义的执行输入 / 主流程继续连线，将原来定义前后的主流程操作直接接起来，保留函数体引线、参数、返回值、位置和定义顺序。旧画布中未连主流程、过去没有导出到主体代码的函数定义也会保留，并同步显示在代码中；保存后 secmd / 可读 seplug 都包含这些完整定义。代码与积木切换、自动恢复、插件绑定仍使用同一套语法和独立脚本 Worker。


## R16 分类插件的受控宿主接口（5.13）

以下命令用于正常加载的 SEPLUG 实例。独立 secmd 运行没有插件作用域，不能使用这些命令。调试规则以插件 ID 隔离。没有通用 invoke、HTTP、任意文件读写、键盘注入或授权内部调用。

| 命令 | 参数 | 返回值／行为 |
| --- | --- | --- |
| RegisterHotkey | Key, Callback=null, Command="", Params={} | 注册 ID（string）。Callback 是函数值；Command 仅允许现有 native.feature 命令和三种 native.hotkey 命令，也可留空只收事件 |
| UnregisterHotkey | Id | 注销本实例 ID，释放对应飞行租约 |
| OpenActorCard / UpdateActorCard | Target={} | 打开／更新查询目标，Target 使用 player_index 及可选玩家身份参数 |
| CloseActorCard | 无 | 关闭本实例卡片 |
| LoadPluginParameters | 无 | 读取本插件 ID 的参数 object |
| SavePluginParameters | Value | 保存参数 object，不执行参数所对应的游戏动作 |
| ChoosePluginFile | Kind="audio" | 用户选择的 MP3/WAV 路径；取消返回 null。不会读取文件内容 |
| ConfirmPluginAction | Message | 原生确认框，默认选择否，返回 bool |
| LoadPluginHookRules | 无 | 已保存的精确路径规则数组 |
| SavePluginHookRules | Rules | 仅保存精确规则数组，不接受指针、索引、通配符 |
| RestorePluginHookRules | 无 | 幂等应用已保存规则，返回带 id 的规则数组；规则属于本实例 |

快捷键事件为 `{id, pressed, released, repeat}`。按下时 pressed=true；松开时 released=true；按住重复时 pressed=true、repeat=true。回调在独立 Worker 中顺序执行，可以调用自定义函数和 Sleep。绑定的 Command 由 Rust 执行：native.hotkey.fly_state 按下／按住约每70ms续租，松开释放；其他绑定动作只在松开执行一次。回调可用来更新状态，不要再重复调用已经绑定给 Command 的动作。

```secmd
let FlyId = "";
let CleanId = "";
def KeyChanged(event) { Print(event); }
def EnableKeys() {
    FlyId = RegisterHotkey("F6", KeyChanged, "native.hotkey.fly_state", {});
    CleanId = RegisterHotkey("F7", KeyChanged, "native.hotkey.destroy_all_entities", {});
}
def DisableKeys() {
    UnregisterHotkey(FlyId);
    UnregisterHotkey(CleanId);
}
```

已被主界面或其他插件占用的按键会拒绝注册。主界面已配置飞行时，先解除该绑定再启用插件飞行，避免两个来源争用原生飞行租约。F4 显隐仍由主界面管理。注册时已经按住的键须先松开再按；切图或按键捕获后也重新等待一次松开。插件停用、移除、脚本未处理异常、游戏断连和窗口重载会释放资源；宿主还会在约1.5秒心跳失联后回收，DLL原有250ms飞行租约仍保留。过载时关闭实例，避免无限积压回调。

卡片由 Rust 工作线程复用 `openclaw.get_crosshair_trace` 游戏查询，查询间隔不少于100ms，无并发重入。卡片内容来自游戏结果，不接受 HTML、URL、窗口名称或自定义载荷。插件之间共用一个卡片窗口，有其他插件持有时拒绝接管。切图后清空并关闭；需要时再次调用 OpenActorCard。Target 保持原查询接口的 player_index 含义；提供 SteamID 时还会核对当前玩家列表身份，失配不查询旧目标。

UI schema 仍为1，旧八种控件兼容。新增 `checkbox`（bool preset/bind/getter/callback）、`file`（file_kind="audio"）；number 可设置 min/max/step，button 可设置 confirm 文本。所有表单控件可显式设 `persist:true`，按其 bind（或 selected_bind）保存参数；保存失败会报告。恢复发生在声明初始化之后、OnLoaded之前，仅设置变量，不调用控件回调。不要把会变化的玩家／实例序号设为持久参数。分类插件不会在加载时重放全部游戏动作，原生开关配置继续由DLL保存。

```json
{"rows":[{"controls":[
  {"type":"checkbox","text":"启用选项","preset":false,"bind":"Enabled","persist":true},
  {"type":"number","preset":1,"bind":"Scale","min":0.1,"max":5,"step":0.1,"persist":true},
  {"type":"file","file_kind":"audio","bind":"AudioPath","persist":true},
  {"type":"button","text":"执行","callback":"Apply","confirm":"确认执行本次操作？"}
]}]}
```

自动参数与显式 SavePluginParameters 共用本插件的参数对象；自行保存时应保留需要的其他字段。参数保存在应用配置目录 plugin-parameters/<plugin_id的SHA256>.json，按完整ID隔离，避免 Windows 文件名大小写与设备保留名冲突。单次参数最大64KiB；不允许自行指定存储路径。插件更新后保持相同 plugin_id 即沿用参数，卸载保留参数以便重新安装恢复。

调试规则格式为 `[{class_full_name:"BlueprintGeneratedClass /Game/Path/BP.BP_C", function_full_name:"Function Package.BP_C.ReceiveBeginPlay"}]`。使用实际扫描显示的完整名称，不根据旧索引猜测。先 SavePluginHookRules 保存，再 RestorePluginHookRules 应用；删掉数组中的某项后保存并恢复即可移除，空数组清除本插件规则。最多128条，后端去重；实际数量还受现有DLL脚本Hook总容量约束。未加载的类／函数会报告错误，已保存的路径仍保留，可在加载后或切图回调重试。卸载清理本实例规则，不清除主界面／其他插件的规则。

插件设计器支持新控件、参数范围和按钮确认。模拟预览只记录这些宿主操作，参数仅存预览内存，不注册真实快捷键、不打开真实卡片、不落盘；模拟确认默认取消，文件选择默认返回null。


## 中文常量：原固定列表（5.13 / R17）

已内置 401 个只读中文常量：实体 37 项、物品 29 项、手持物品 28 项、物件 307 项。它们的值都是原固定列表中的完整类软路径，不需要先扫描游戏类。动态 Actor 与静态网格体列表的内容不声明为常量，以免游戏更新、扫描范围变化导致代码名称漂移。原固定物件列表保持原样。

常量直接填写名称，不加引号或括号。输入“实体_”“物品_”“手持物品_”“物件_”会提供代码补全；悬浮可看到原名称和完整路径。小白模式同样可用。重复名称在同一类别内按原列表顺序追加 `_2` 等后缀，特殊符号转换为下划线；以本页目录和代码提示显示的名称为准。

```secmd
Print(实体_细菌);
let 实体类路径 = 实体_细菌;
Print(实体类路径);
```

把常量传给原生生成函数时，参数仍与对应控件一致，例如：

```secmd
RunNative("native.feature.WBP_SpawnObject.Button", {ComboBoxString_1: 物件_地板, player_index: 0});
```

在图形化左侧选择“中文常量（原固定列表）”，拖入常量积木，将右侧“类软路径”圆形引线接到函数参数。常量没有执行引线或可修改文本框。代码、图形化、`.secmd` 保存和 `.seplug` 插件执行共用相同的常量名称和值；同步 Hook 可捕获常量用于比较，游戏操作仍须遵守 Hook 原有线程规则。常量不授予额外功能权限。

“物件生成”左侧 Actor 类列表与静态网格体列表现在取自 DLL 运行时扫描，按名称首字母排序，同名资源保留各自完整软路径。读取资源注册表、继承链和已加载对象，缺少继承信息的类使用原有异步加载队列确认；不会为了填列表同步加载全部模型。扫描中可使用已经显示的结果，完成状态与加载失败提示仍保留。右侧 307 项物件固定列表不改。

### 全部中文常量目录

| 常量 | 原固定列表名称 | 完整类软路径 |
| --- | --- | --- |
| `实体_细菌` | 细菌 | `/Game/Entity/AI/Bacteria_BP.Bacteria_BP_C` |
| `实体_细菌_不打人` | 细菌（不打人） | `/Game/Entity/Howler_BP.Howler_BP_C` |
| `实体_窃皮者` | 窃皮者 | `/Game/Entity/SkinStealer/BP_SkinStealer.BP_SkinStealer_C` |
| `实体_拿手电的窃皮` | 拿手电的窃皮 | `/Game/Entity/SkinStealer/Cave/BP_SkinStealer_Cave.BP_SkinStealer_Cave_C` |
| `实体_Level_0_1窃皮` | Level 0.1窃皮 | `/Game/Entity/SkinStealer/BP_SkinStealer_Level07.BP_SkinStealer_Level07_C` |
| `实体_狗哥` | 狗哥 | `/Game/Entity/Hound/BP_Hound.BP_Hound_C` |
| `实体_Level_Fun派对客` | Level Fun派对客 | `/Game/Entity/PartyGoerDark/BP_DarkPartyGoer.BP_DarkPartyGoer_C` |
| `实体_Level_Run派对客` | Level Run派对客 | `/Game/Entity/BP_CheatParty.BP_CheatParty_C` |
| `实体_the_end` | the end | `/Game/Entity/Scratcher_BP.Scratcher_BP_C` |
| `实体_管道笑魇` | 管道笑魇 | `/Game/Entity/Smiler_BP.Smiler_BP_C` |
| `实体_熄灯悲尸` | 熄灯悲尸 | `/Game/Entity/Wretch/BP_Wretch.BP_Wretch_C` |
| `实体_七层之物_有bug` | 七层之物 (有bug） | `/Game/Entity/Fish/BP_Fish.BP_Fish_C` |
| `实体_七层之物会转圈` | 七层之物会转圈 | `/Game/Entity/Fish/BP_Fish_Scare.BP_Fish_Scare_C` |
| `实体_木偶人` | 木偶人 | `/Game/Entity/AnimatedDoll/BP_Animation.BP_Animation_C` |
| `实体_小飞蛾` | 小飞蛾 | `/Game/Entity/DeathMoth/MaleMoths/BP_Moths.BP_Moths_C` |
| `实体_大飞蛾` | 大飞蛾 | `/Game/Entity/DeathMoth/FemaleMoth/BP_Moth.BP_Moth_C` |
| `实体_洞穴飞蛾` | 洞穴飞蛾 | `/Game/Entity/DeathMoth/FemaleMoth/BP_Cave_Moth.BP_Cave_Moth_C` |
| `实体_道路无面人` | 道路无面人 | `/Game/Entity/Faceling/Road/BP_Faceling_Road.BP_Faceling_Road_C` |
| `实体_拿电锯的五面人` | 拿电锯的五面人 | `/Game/Entity/Faceling/BP_Faceling.BP_Faceling_C` |
| `实体_骨盗` | 骨盗 | `/Game/Entity/BoneThief/BP_BoneThief.BP_BoneThief_C` |
| `实体_肢团` | 肢团 | `/Game/Entity/Clumps/BP_Clump.BP_Clump_C` |
| `实体_水池的肢团` | 水池的肢团 | `/Game/Entity/Clumps/Poolrooms/BP_Clump_Poolrooms.BP_Clump_Poolrooms_C` |
| `实体_Level_Fun_门后派对客_会消失` | Level Fun+门后派对客(会消失) | `/Game/Entity/HidingPartyGoer/BP_HidingPartygoer.BP_HidingPartygoer_C` |
| `实体_派对之主` | 派对之主 | `/Game/Entity/PartyHost/BP_PartyHost.BP_PartyHost_C` |
| `实体_Level_笑脸_跑巨快` | Level ！-！笑脸（跑巨快） | `/Game/Entity/RoamingSmiler/BP_Roaming_Smiler.BP_Roaming_Smiler_C` |
| `实体_新版派对客_会走动` | 新版派对客（会走动） | `/Game/Entity/RoamingPartyGoer/BP_RoamingPartygoer.BP_RoamingPartygoer_C` |
| `实体_新版慢派对客` | 新版慢派对客 | `/Game/Entity/RoamingPartyGoer/BP_RoamingPartygoer_Slow.BP_RoamingPartygoer_Slow_C` |
| `实体_快速派对客` | 快速派对客 | `/Game/Entity/RoamingPartyGoer/BP_RoamingPartygoer_Idle.BP_RoamingPartygoer_Idle_C` |
| `实体_扫兴客` | 扫兴客 | `/Game/Entity/PartyPooper/BP_Partypooper.BP_Partypooper_C` |
| `实体_水解细菌` | 水解细菌 | `/Game/Entity/HydroPlague/BP_HydroPlague.BP_HydroPlague_C` |
| `实体_崩溃` | 崩溃 | `/Game/Entity/AranaeMembri/BP_Membri.BP_Membri_C` |
| `实体_房间悲尸` | 房间悲尸 | `/Game/Entity/Wretch/BP_Wretch_House.BP_Wretch_House_C` |
| `实体_地下悲尸` | 地下悲尸 | `/Game/Entity/Wretch/BP_Wretch_Basement.BP_Wretch_Basement_C` |
| `实体_电水` | 电水 | `/Game/ElectricalStation/Electricity/BP_ElectricPuddle.BP_ElectricPuddle_C` |
| `实体_Kitty` | Kitty | `/Game/Entity/Entity974/BP_Entity974.BP_Entity974_C` |
| `实体_鲨鱼` | 鲨鱼 | `/Game/LevelPlasticMariana/Blueprints/Entity/BP_PMShark.BP_PMShark_C` |
| `实体_抓挠者_PM` | 抓挠者_PM | `/Game/Entity/Scratcher_BP_PM.Scratcher_BP_PM_C` |
| `物品_杏仁水` | 杏仁水 | `/Game/NewInventorySystem/DroppedItems/BP_DroppedItem_AlmondWater.BP_DroppedItem_AlmondWater_C` |
| `物品_杏仁瓶` | 杏仁瓶 | `/Game/NewInventorySystem/DroppedItems/BP_DroppedItem_AlmondBottle.BP_DroppedItem_AlmondBottle_C` |
| `物品_杀虫剂` | 杀虫剂 | `/Game/NewInventorySystem/DroppedItems/BP_DroppedItem_BugSpray.BP_DroppedItem_BugSpray_C` |
| `物品_撬棍` | 撬棍 | `/Game/NewInventorySystem/DroppedItems/BP_DroppedItem_Crowbar.BP_DroppedItem_Crowbar_C` |
| `物品_巧克力` | 巧克力 | `/Game/NewInventorySystem/DroppedItems/BP_DroppedItem_EnergyBar.BP_DroppedItem_EnergyBar_C` |
| `物品_手电筒` | 手电筒 | `/Game/NewInventorySystem/DroppedItems/BP_DroppedItem_Flashlight.BP_DroppedItem_Flashlight_C` |
| `物品_飞蛾果冻` | 飞蛾果冻 | `/Game/NewInventorySystem/DroppedItems/BP_DroppedItem_Jelly.BP_DroppedItem_Jelly_C` |
| `物品_果汁` | 果汁 | `/Game/NewInventorySystem/DroppedItems/BP_DroppedItem_Juice.BP_DroppedItem_Juice_C` |
| `物品_激光雷达扫描仪` | 激光雷达扫描仪 | `/Game/NewInventorySystem/DroppedItems/BP_DroppedItem_LiDAR.BP_DroppedItem_LiDAR_C` |
| `物品_液体疼痛` | 液体疼痛 | `/Game/NewInventorySystem/DroppedItems/BP_DroppedItem_LiquidPain.BP_DroppedItem_LiquidPain_C` |
| `物品_飞蛾探测仪` | 飞蛾探测仪 | `/Game/NewInventorySystem/DroppedItems/BP_DroppedItem_Thermometer.BP_DroppedItem_Thermometer_C` |
| `物品_电锯` | 电锯 | `/Game/NewInventorySystem/DroppedItems/BP_DroppedItem_Chainsaw.BP_DroppedItem_Chainsaw_C` |
| `物品_潜水头盔` | 潜水头盔 | `/Game/NewInventorySystem/DroppedItems/BP_DroppedItem_DivingHelmet.BP_DroppedItem_DivingHelmet_C` |
| `物品_信号枪` | 信号枪 | `/Game/NewInventorySystem/DroppedItems/BP_DroppedItem_FlareGun.BP_DroppedItem_FlareGun_C` |
| `物品_对讲机` | 对讲机 | `/Game/NewInventorySystem/DroppedItems/BP_DroppedItem_WalkieTalkie.BP_DroppedItem_WalkieTalkie_C` |
| `物品_鞭炮` | 鞭炮 | `/Game/NewInventorySystem/DroppedItems/BP_DroppedItem_Firework.BP_DroppedItem_Firework_C` |
| `物品_3999的小票` | 3999的小票 | `/Game/NewInventorySystem/DroppedItems/BP_DroppedItem_Ticket.BP_DroppedItem_Ticket_C` |
| `物品_红色荧光棒` | 红色荧光棒 | `/Game/NewInventorySystem/DroppedItems/BP_DroppedItem_Glowstick_Red.BP_DroppedItem_Glowstick_Red_C` |
| `物品_黄色荧光棒` | 黄色荧光棒 | `/Game/NewInventorySystem/DroppedItems/BP_DroppedItem_Glowstick_Yellow.BP_DroppedItem_Glowstick_Yellow_C` |
| `物品_绿色荧光棒` | 绿色荧光棒 | `/Game/NewInventorySystem/DroppedItems/BP_DroppedItem_Glowstick.BP_DroppedItem_Glowstick_C` |
| `物品_蓝色荧光棒` | 蓝色荧光棒 | `/Game/NewInventorySystem/DroppedItems/BP_DroppedItem_Glowstick_Blue.BP_DroppedItem_Glowstick_Blue_C` |
| `物品_照相机` | 照相机 | `/Game/NewInventorySystem/DroppedItems/BP_DroppedItem_Camera.BP_DroppedItem_Camera_C` |
| `物品_绳子` | 绳子 | `/Game/NewInventorySystem/DroppedItems/BP_DroppedItem_Rope.BP_DroppedItem_Rope_C` |
| `物品_刀子` | 刀子 | `/Game/NewInventorySystem/DroppedItems/BP_DroppedItem_Knife.BP_DroppedItem_Knife_C` |
| `物品_玩具` | 玩具 | `/Game/NewInventorySystem/DroppedItems/BP_DroppedItem_Toy.BP_DroppedItem_Toy_C` |
| `物品_MyCustomItem` | MyCustomItem | `/Game/NewInventorySystem/DroppedItems/BP_DroppedItem_MyCustomItem.BP_DroppedItem_MyCustomItem_C` |
| `物品_塑料棒球` | 塑料棒球 | `/Game/NewInventorySystem/DroppedItems/BP_DroppedItem_BallPit.BP_DroppedItem_BallPit_C` |
| `物品_塑料棒球2` | 塑料棒球2 | `/Game/NewInventorySystem/DroppedItems/BP_DroppedItem_Ball.BP_DroppedItem_Ball_C` |
| `物品_背心灯` | 背心灯 | `/Game/Level_WinterPlaypark/Blueprints/VestLight/BP_DroppedItem_VestLight.BP_DroppedItem_VestLight_C` |
| `手持物品_杏仁水` | 杏仁水 | `/Game/NewInventorySystem/Items/BP_Item_AlmondWater.BP_Item_AlmondWater_C` |
| `手持物品_杏仁瓶` | 杏仁瓶 | `/Game/NewInventorySystem/Items/BP_Item_AlmondBottle.BP_Item_AlmondBottle_C` |
| `手持物品_杀虫剂` | 杀虫剂 | `/Game/NewInventorySystem/Items/BP_Item_BugSpray.BP_Item_BugSpray_C` |
| `手持物品_撬棍` | 撬棍 | `/Game/NewInventorySystem/Items/BP_Item_Crowbar.BP_Item_Crowbar_C` |
| `手持物品_巧克力` | 巧克力 | `/Game/NewInventorySystem/Items/BP_EnergyBar.BP_EnergyBar_C` |
| `手持物品_手电筒` | 手电筒 | `/Game/NewInventorySystem/Items/BP_Item_Flashlight.BP_Item_Flashlight_C` |
| `手持物品_飞蛾果冻` | 飞蛾果冻 | `/Game/NewInventorySystem/Items/BP_MothJelly.BP_MothJelly_C` |
| `手持物品_果汁` | 果汁 | `/Game/NewInventorySystem/Items/BP_Juice.BP_Juice_C` |
| `手持物品_激光雷达扫描仪` | 激光雷达扫描仪 | `/Game/NewInventorySystem/Items/BP_Scanner.BP_Scanner_C` |
| `手持物品_液体疼痛` | 液体疼痛 | `/Game/NewInventorySystem/Items/BP_Liquid_Pain.BP_Liquid_Pain_C` |
| `手持物品_飞蛾探测仪` | 飞蛾探测仪 | `/Game/NewInventorySystem/Items/BP_Thermometer.BP_Thermometer_C` |
| `手持物品_电锯` | 电锯 | `/Game/NewInventorySystem/Items/BP_Item_Chainsaw.BP_Item_Chainsaw_C` |
| `手持物品_潜水头盔` | 潜水头盔 | `/Game/NewInventorySystem/Items/BP_Diving_Helmet.BP_Diving_Helmet_C` |
| `手持物品_信号枪` | 信号枪 | `/Game/NewInventorySystem/Items/BP_FlareGun.BP_FlareGun_C` |
| `手持物品_对讲机` | 对讲机 | `/Game/NewInventorySystem/Items/BP_WalkieTalkie.BP_WalkieTalkie_C` |
| `手持物品_鞭炮` | 鞭炮 | `/Game/NewInventorySystem/Items/BP_Item_Firework.BP_Item_Firework_C` |
| `手持物品_3999的小票` | 3999的小票 | `/Game/NewInventorySystem/Items/BP_Item_Ticket.BP_Item_Ticket_C` |
| `手持物品_红色荧光棒` | 红色荧光棒 | `/Game/NewInventorySystem/Items/BP_Item_Glowstick_Red.BP_Item_Glowstick_Red_C` |
| `手持物品_黄色荧光棒` | 黄色荧光棒 | `/Game/NewInventorySystem/Items/BP_Item_Glowstick_Yellow.BP_Item_Glowstick_Yellow_C` |
| `手持物品_绿色荧光棒` | 绿色荧光棒 | `/Game/NewInventorySystem/Items/BP_Item_Glowstick.BP_Item_Glowstick_C` |
| `手持物品_蓝色荧光棒` | 蓝色荧光棒 | `/Game/NewInventorySystem/Items/BP_Item_Glowstick_Blue.BP_Item_Glowstick_Blue_C` |
| `手持物品_照相机` | 照相机 | `/Game/NewInventorySystem/Items/BP_Item_Camera.BP_Item_Camera_C` |
| `手持物品_绳子` | 绳子 | `/Game/NewInventorySystem/Items/BP_Rope.BP_Rope_C` |
| `手持物品_刀子` | 刀子 | `/Game/NewInventorySystem/Items/BP_Item_Knife.BP_Item_Knife_C` |
| `手持物品_玩具` | 玩具 | `/Game/NewInventorySystem/Items/BP_Item_Toy.BP_Item_Toy_C` |
| `手持物品_MyCustomItem` | MyCustomItem | `/Game/Items/BP_MyCustomItem.BP_MyCustomItem_C` |
| `手持物品_塑料棒球` | 塑料棒球 | `/Game/NewInventorySystem/Items/BP_Item_PlasticBall.BP_Item_PlasticBall_C` |
| `手持物品_背心灯` | 背心灯 | `/Game/Level_WinterPlaypark/Blueprints/VestLight/BP_item_VestLight.BP_item_VestLight_C` |
| `物件_地板` | 地板 | `/Game/TheEnd3/BP_Floor.BP_Floor_C` |
| `物件_带电的水` | 带电的水 | `/Game/ElectricalStation/Electricity/BP_ElectricPuddle.BP_ElectricPuddle_C` |
| `物件_海洋灯塔` | 海洋灯塔 | `/Game/OceanLevel/BP_Lighthouse.BP_Lighthouse_C` |
| `物件_level7水底` | level7水底 | `/Game/OceanLevel/BP_Underwater.BP_Underwater_C` |
| `物件_电视机` | 电视机 | `/Game/TheEnd2/BP_TV.BP_TV_C` |
| `物件_94汽车` | 94汽车 | `/Game/Level94/BP_AlmondTruck_2.BP_AlmondTruck_2_C` |
| `物件_94扬声柱` | 94扬声柱 | `/Game/Level94/BP_Siren.BP_Siren_C` |
| `物件_94房子` | 94房子 | `/Game/Level94/BP_House_Level94.BP_House_Level94_C` |
| `物件_气球` | 气球 | `/Game/Interactables/BP_Balloon.BP_Balloon_C` |
| `物件_洞穴吊桥` | 洞穴吊桥 | `/Game/Blueprints/RopeBridge/BP_RopeBridge.BP_RopeBridge_C` |
| `物件_level05卷帘门` | level05卷帘门 | `/Game/Level05/BP_RollingDoor.BP_RollingDoor_C` |
| `物件_05被木板封住的门` | 05被木板封住的门 | `/Game/Level05/BP_Plank_Door.BP_Plank_Door_C` |
| `物件_变成雨天` | 变成雨天 | `/Game/UltraDynamicSky/Blueprints/Ultra_Dynamic_Weather.Ultra_Dynamic_Weather_C` |
| `物件_变成晴天` | 变成晴天 | `/Game/UltraDynamicSky/Blueprints/Ultra_Dynamic_Sky.Ultra_Dynamic_Sky_C` |
| `物件_level9的树` | level9的树 | `/Game/SuburbNeighborhoodHousePack/Meshes_usable/Trees_usable/BP_Tree_Skinned_Large.BP_Tree_Skinned_Large_C` |
| `物件_大风车` | 大风车 | `/Game/WindTurbines/Blueprints/BP_Old_WindTurbine.BP_Old_WindTurbine_C` |
| `物件_海洋的声音` | 海洋的声音 | `/Game/OceanLevel/BP_Storm_Volume.BP_Storm_Volume_C` |
| `物件_信号枪子弹` | 信号枪子弹 | `` |
| `物件_海洋笼子` | 海洋笼子 | `/Game/ScarySharkPack/Blueprints/BP_Cage.BP_Cage_C` |
| `物件_月亮` | 月亮 | `` |
| `物件_玩家出生点` | 玩家出生点 | `/Script/Engine.PlayerStart` |
| `物件_小丑圆方块` | 小丑圆方块 | `/Game/Level94/CirclePushable.CirclePushable_C` |
| `物件_小丑正方块` | 小丑正方块 | `/Game/Level94/SquarePushable.SquarePushable_C` |
| `物件_小丑星_正方块` | 小丑星+正方块 | `/Game/Level94/AllPushable.AllPushable_C` |
| `物件_小丑星方块` | 小丑星方块 | `/Game/Level94/StarPushable.StarPushable_C` |
| `物件_水下灯` | 水下灯 | `/Game/OceanLevel/BP_UnderwaterLight.BP_UnderwaterLight_C` |
| `物件_海洋窗户` | 海洋窗户 | `/Game/OceanLevel/BP_Window.BP_Window_C` |
| `物件_鱼` | 鱼 | `/Game/OceanLevel/BP_Fish_Manager.BP_Fish_Manager_C` |
| `物件_Theend的磁带` | Theend的磁带 | `/Game/TheEnd2/Tape_BP.Tape_BP_C` |
| `物件_钥匙` | 钥匙 | `/Game/Interactables/BP_KeyPiece.BP_KeyPiece_C` |
| `物件_闪电` | 闪电 | `/Game/UltraDynamicSky/Blueprints/Weather_Effects/Weather_Presets/Thunderstorm.Thunderstorm_C` |
| `物件_光` | 光 | `/Script/Engine.DirectionalLight` |
| `物件_hub的94` | hub的94 | `/Game/TheHub/Level94/BP_Hub_94.BP_Hub_94_C` |
| `物件_圣诞节冰块` | 圣诞节冰块 | `/Game/Events/Christmas/BP_Ice.BP_Ice_C` |
| `物件_传送门` | 传送门 | `/Game/Core/Portal.Portal_C` |
| `物件_衣柜` | 衣柜 | `/Game/Interactables/BP_Wardrobe.BP_Wardrobe_C` |
| `物件_电闸` | 电闸 | `/Game/Interactables/BP_Timed_Lever.BP_Timed_Lever_C` |
| `物件_净化悲尸的` | 净化悲尸的？ | `/Game/Interactables/BP_Almond_Shower.BP_Almond_Shower_C` |
| `物件_188的电梯` | 188的电梯 | `/Game/Interactables/BP_Elevator_188.BP_Elevator_188_C` |
| `物件_94的绳子` | 94的绳子 | `/Game/Interactables/BP_Level94Rope.BP_Level94Rope_C` |
| `物件_气阀` | 气阀 | `/Game/Interactables/BP_Vent.BP_Vent_C` |
| `物件_绳子` | 绳子 | `/Game/Interactables/BP_Rope_Floor.BP_Rope_Floor_C` |
| `物件_抓悲尸的` | 抓悲尸的 | `/Game/Level9/Basement/Trap/BP_Trap.BP_Trap_C` |
| `物件_地下室放杏仁瓶的机器` | 地下室放杏仁瓶的机器 | `/Game/Interactables/BP_AlmondStation.BP_AlmondStation_C` |
| `物件_享乐层检测` | 享乐层检测 | `/Game/Events/BP_EventManager_Fun.BP_EventManager_Fun_C` |
| `物件_闪电系统` | 闪电系统 | `/Game/Office/BP_LightningSystem.BP_LightningSystem_C` |
| `物件_闪电检测` | 闪电检测 | `/Game/Office/BP_LightningVolume.BP_LightningVolume_C` |
| `物件_浴室门` | 浴室门 | `/Game/Interactables/BP_Bathroom_Door.BP_Bathroom_Door_C` |
| `物件_94床` | 94床 | `/Game/Interactables/BP_Bed.BP_Bed_C` |
| `物件_飞蛾出口门` | 飞蛾出口门 | `/Game/Interactables/BP_BoilerDoor.BP_BoilerDoor_C` |
| `物件_机柜底座` | 机柜底座 | `/Game/Interactables/BP_Cabinet_Base.BP_Cabinet_Base_C` |
| `物件_机柜内阁` | 机柜内阁 | `/Game/Interactables/BP_Cabinet.BP_Cabinet_C` |
| `物件_相机按钮` | 相机按钮 | `/Game/Interactables/BP_CameraButton.BP_CameraButton_C` |
| `物件_橱柜车库` | 橱柜车库 | `/Game/Interactables/BP_Closet_Garage.BP_Closet_Garage_C` |
| `物件_衣橱` | 衣橱 | `/Game/Interactables/BP_Closet.BP_Closet_C` |
| `物件_选色器` | 选色器 | `/Game/Interactables/BP_ColorPicker.BP_ColorPicker_C` |
| `物件_电脑` | 电脑 | `/Game/Interactables/BP_Computer.BP_Computer_C` |
| `物件_接头阀` | 接头阀 | `/Game/Interactables/BP_ConnectorValve.BP_ConnectorValve_C` |
| `物件_暗门` | 暗门 | `/Game/Interactables/BP_DarkDoor.BP_DarkDoor_C` |
| `物件_潜水装备` | 潜水装备 | `/Game/Interactables/BP_DivingGear.BP_DivingGear_C` |
| `物件_门框` | 门框 | `/Game/Interactables/BP_Door_frame_Blueprint.BP_Door_frame_Blueprint_C` |
| `物件_双门` | 双门 | `/Game/Interactables/BP_DoubleDoor.BP_DoubleDoor_C` |
| `物件_抽屉底座` | 抽屉底座 | `/Game/Interactables/BP_Drawer_Base.BP_Drawer_Base_C` |
| `物件_抽屉内阁` | 抽屉内阁 | `/Game/Interactables/BP_Drawer.BP_Drawer_C` |
| `物件_未命名` | ？？ | `/Game/Interactables/BP_Dumbwaiter.BP_Dumbwaiter_C` |
| `物件_电梯按钮` | 电梯按钮 | `/Game/Interactables/BP_ElevatorButton.BP_ElevatorButton_C` |
| `物件_出口门` | 出口门 | `/Game/Interactables/BP_ExitDoor.BP_ExitDoor_C` |
| `物件_火灾报警器` | 火灾报警器 | `/Game/Interactables/BP_FireAlarm.BP_FireAlarm_C` |
| `物件_Levelfun门` | Levelfun门 | `/Game/Interactables/BP_FunDoor.BP_FunDoor_C` |
| `物件_保险丝盒底座` | 保险丝盒底座 | `/Game/Interactables/BP_Fusebox_Base.BP_Fusebox_Base_C` |
| `物件_窃皮车库门` | 窃皮车库门 | `/Game/Interactables/BP_GarageDoor.BP_GarageDoor_C` |
| `物件_储物柜` | 储物柜 | `/Game/Interactables/BP_HideActor_Locker.BP_HideActor_Locker_C` |
| `物件_酒店说明` | 酒店说明 | `/Game/Interactables/BP_Hotel_Note.BP_Hotel_Note_C` |
| `物件_酒店门` | 酒店门 | `/Game/Interactables/BP_HotelDoor.BP_HotelDoor_C` |
| `物件_酒店双门` | 酒店双门 | `/Game/Interactables/BP_HotelDoors.BP_HotelDoors_C` |
| `物件_酒店锁` | 酒店锁 | `/Game/Interactables/BP_HotelLock.BP_HotelLock_C` |
| `物件_轮毂门` | 轮毂门 | `/Game/Interactables/BP_HubDoor2.BP_HubDoor2_C` |
| `物件_工业门` | 工业门 | `/Game/Interactables/BP_IndustrialDoor_2.BP_IndustrialDoor_2_C` |
| `物件_钥匙旋钮` | 钥匙旋钮 | `/Game/Interactables/BP_KeyTurn.BP_KeyTurn_C` |
| `物件_实验室门` | 实验室门 | `/Game/Interactables/BP_LabDoor.BP_LabDoor_C` |
| `物件_梯` | 梯 | `/Game/Interactables/BP_Ladder.BP_Ladder_C` |
| `物件_梯门` | 梯门 | `/Game/Interactables/BP_LadderDoor.BP_LadderDoor_C` |
| `物件_梯段` | 梯段 | `/Game/Interactables/BP_LadderPiece.BP_LadderPiece_C` |
| `物件_梯带` | 梯带 | `/Game/Interactables/BP_Latch.BP_Latch_C` |
| `物件_锁存器` | 锁存器 | `/Game/Interactables/BP_Level94_Door.BP_Level94_Door_C` |
| `物件_Level94门` | Level94门 | `/Game/Interactables/BP_Level94Rope.BP_Level94Rope_C` |
| `物件_Level94绳索` | Level94绳索 | `/Game/Interactables/BP_LightSwitch.BP_LightSwitch_C` |
| `物件_灯开关` | 灯开关 | `/Game/Interactables/BP_Lock_5.BP_Lock_5_C` |
| `物件_锁` | 锁 | `/Game/Interactables/BP_LockedDoor.BP_LockedDoor_C` |
| `物件_锁着的门` | 锁着的门 | `/Game/Interactables/BP_Locker_3.BP_Locker_3_C` |
| `物件_锁的储物柜` | 锁的储物柜 | `/Game/Interactables/BP_MailBox.BP_MailBox_C` |
| `物件_邮箱` | 邮箱 | `/Game/Interactables/BP_MEGDoor.BP_MEGDoor_C` |
| `物件_MEG门` | MEG门 | `/Game/Interactables/BP_metaldoors.BP_metaldoors_C` |
| `物件_金属门` | 金属门 | `/Game/Interactables/BP_OfficeDoor.BP_OfficeDoor_C` |
| `物件_办公室门` | 办公室门 | `/Game/Interactables/BP_PadLock.BP_PadLock_C` |
| `物件_挂锁` | 挂锁 | `/Game/Interactables/BP_Painting.BP_Painting_C` |
| `物件_板子` | 板子 | `/Game/Interactables/BP_PlankWall.BP_PlankWall_C` |
| `物件_过山车` | 过山车 | `/Game/Interactables/BP_RollerCoaster.BP_RollerCoaster_C` |
| `物件_可以爬的绳子_送到_0_0_0` | 可以爬的绳子（送到 0 0 0） | `/Game/Interactables/BP_RopeZone.BP_RopeZone_C` |
| `物件_阴影灯开关` | 阴影灯开关 | `/Game/Interactables/BP_ShadowLight_Switch.BP_ShadowLight_Switch_C` |
| `物件_单门` | 单门 | `/Game/Interactables/BP_SingleDoor.BP_SingleDoor_C` |
| `物件_锁的小门` | 锁的小门 | `/Game/Interactables/BP_SmallDoor.BP_SmallDoor_C` |
| `物件_台面板` | 台面板 | `/Game/Interactables/BP_StationsPanel.BP_StationsPanel_C` |
| `物件_终端开关` | 终端开关 | `/Game/Interactables/BP_TerminalSwitch.BP_TerminalSwitch_C` |
| `物件_阀门` | 阀门 | `/Game/Interactables/BP_Valve.BP_Valve_C` |
| `物件_自动售货机` | 自动售货机 | `/Game/Interactables/BP_VendingMachine.BP_VendingMachine_C` |
| `物件_窗口选择器` | 窗口选择器 | `/Game/Interactables/BP_WindowPicker.BP_WindowPicker_C` |
| `物件_level0晕区` | level0晕区 | `/Game/Maps/Level0/BP_NoClip_Zone.BP_NoClip_Zone_C` |
| `物件_仓式电梯` | 仓式电梯 | `/Game/Garage/BP_Utility_Elevator.BP_Utility_Elevator_C` |
| `物件_levelrun检测区` | levelrun检测区 | `/Game/LevelRun/BP_SpawnTrigger.BP_SpawnTrigger_C` |
| `物件_levelrun掉灯` | levelrun掉灯 | `/Game/LevelRun/BP_LampFall.BP_LampFall_C` |
| `物件_levelrun反作弊区域` | levelrun反作弊区域 | `/Game/LevelRun/BP_CheatTrigger.BP_CheatTrigger_C` |
| `物件_办公室的未知传送` | 办公室的未知传送 | `/Game/Office/BP_FallBox.BP_FallBox_C` |
| `物件_level9的出口门检` | level9的出口门检 | `/Game/CardReader/BP/BP_CardReader.BP_CardReader_C` |
| `物件_level9的地图` | level9的地图 | `/Game/Level9/BP/BP_LevelMap.BP_LevelMap_C` |
| `物件_level9的门` | level9的门 | `/Game/Level9/BP/BP_LockedDoor.BP_LockedDoor_C` |
| `物件_level9的电脑` | level9的电脑 | `/Game/Level9/BP/BP_Morse_Lamp.BP_Morse_Lamp_C` |
| `物件_leveltun倒下的垫子` | leveltun倒下的垫子 | `/Game/LevelRun/BP_Cabinet.BP_Cabinet_C` |
| `物件_pipe杀虫剂` | pipe杀虫剂 | `/Game/Hotel/BP_PipeSpray.BP_PipeSpray_C` |
| `物件_管道喷气` | 管道喷气 | `/Game/Pipes/BP_SpawnTrigger.BP_SpawnTrigger_C` |
| `物件_管道笑脸生成点` | 管道笑脸生成点 | `/Game/Pipes/BP_SmokeScare.BP_SmokeScare_C` |
| `物件_没理智提示文本` | 没理智提示文本 | `/Game/Hints/BP_Sanity_HintTrigger.BP_Sanity_HintTrigger_C` |
| `物件_取出身份证提示` | 取出身份证提示 | `/Game/Hints/BP_IDHint.BP_IDHint_C` |
| `物件_派对房1号桌` | 派对房1号桌 | `/Game/Fun/Party_Prop_1.Party_Prop_1_C` |
| `物件_派对房2号桌` | 派对房2号桌 | `/Game/Fun/Party_Prop_2.Party_Prop_2_C` |
| `物件_派对房3号桌` | 派对房3号桌 | `/Game/Fun/Party_Prop_3.Party_Prop_3_C` |
| `物件_派对房4号桌` | 派对房4号桌 | `/Game/Fun/Party_Prop_4.Party_Prop_4_C` |
| `物件_派对房5号桌` | 派对房5号桌 | `/Game/Fun/Party_Prop_5.Party_Prop_5_C` |
| `物件_派对房6号桌` | 派对房6号桌 | `/Game/Fun/Party_Prop_6.Party_Prop_6_C` |
| `物件_levelfun荧光棒` | levelfun荧光棒 | `/Game/Fun/BP_Glowstick.BP_Glowstick_C` |
| `物件_熄灯探测仪扫描块` | 熄灯探测仪扫描块 | `/Game/LightsOut/BP_LightFade_Box.BP_LightFade_Box_C` |
| `物件_熄灯的灯` | 熄灯的灯 | `/Game/Entity/Wretch/BP_Wretch_House.BP_Wretch_House_C` |
| `物件_单个气球` | 单个气球 | `/Game/Interactables/BP_Balloon_Float.BP_Balloon_Float_C` |
| `物件_大树` | 大树 | `/Game/SuburbNeighborhoodHousePack/Meshes_usable/Trees_usable/BP_Tree_Skinned_LargeSplit.BP_Tree_Skinned_LargeSplit_C` |
| `物件_小树` | 小树 | `/Game/SuburbNeighborhoodHousePack/Meshes_usable/Trees_usable/BP_Tree_Skinned_Small.BP_Tree_Skinned_Small_C` |
| `物件_中大树` | 中大树 | `/Game/SuburbNeighborhoodHousePack/Meshes_usable/Trees_usable/BP_Tree_Static_Large.BP_Tree_Static_Large_C` |
| `物件_超大树` | 超大树 | `/Game/SuburbNeighborhoodHousePack/Meshes_usable/Trees_usable/BP_Tree_Static_LargeSplit.BP_Tree_Static_LargeSplit_C` |
| `物件_浴室台子` | 浴室台子 | `/Game/AtmosphericHouse/Blueprints/BP_Bathroom_cabinet.BP_Bathroom_cabinet_C` |
| `物件_浴室水槽` | 浴室水槽 | `/Game/AtmosphericHouse/Blueprints/BP_Bathroom_sink.BP_Bathroom_sink_C` |
| `物件_浴室双水槽` | 浴室双水槽 | `/Game/AtmosphericHouse/Blueprints/BP_Bathroom_sink_double.BP_Bathroom_sink_double_C` |
| `物件_书架` | 书架 | `/Game/AtmosphericHouse/Blueprints/BP_Bookshelf.BP_Bookshelf_C` |
| `物件_6X书架` | 6X书架 | `/Game/AtmosphericHouse/Blueprints/BP_Bookshelf_6x.BP_Bookshelf_6x_C` |
| `物件_书架壁炉` | 书架壁炉 | `` |
| `物件_机柜A` | 机柜A | `/Game/AtmosphericHouse/Blueprints/BP_Cabinet_A.BP_Cabinet_A_C` |
| `物件_机柜B` | 机柜B | `/Game/AtmosphericHouse/Blueprints/BP_Cabinet_B.BP_Cabinet_B_C` |
| `物件_机柜C` | 机柜C | `/Game/AtmosphericHouse/Blueprints/BP_Cabinet_C.BP_Cabinet_C_C` |
| `物件_机柜D` | 机柜D | `/Game/AtmosphericHouse/Blueprints/BP_Cabinet_d.BP_Cabinet_d_C` |
| `物件_窗帘长双窗` | 窗帘长双窗 | `/Game/AtmosphericHouse/Blueprints/BP_Curtains_long_doublewindow.BP_Curtains_long_doublewindow_C` |
| `物件_窗帘长单窗` | 窗帘长单窗 | `/Game/AtmosphericHouse/Blueprints/BP_Curtains_long_singlewindow.BP_Curtains_long_singlewindow_C` |
| `物件_窗帘短单窗` | 窗帘短单窗 | `/Game/AtmosphericHouse/Blueprints/BP_Curtains_short_doublewindow.BP_Curtains_short_doublewindow_C` |
| `物件_单门框` | 单门框 | `` |
| `物件_梳妆台A` | 梳妆台A | `/Game/AtmosphericHouse/Blueprints/BP_Dresser_A.BP_Dresser_A_C` |
| `物件_梳妆台B` | 梳妆台B | `/Game/AtmosphericHouse/Blueprints/BP_Dresser_B.BP_Dresser_B_C` |
| `物件_梳妆台C` | 梳妆台C | `/Game/AtmosphericHouse/Blueprints/BP_Dresser_C.BP_Dresser_C_C` |
| `物件_冰箱` | 冰箱 | `` |
| `物件_浴帘` | 浴帘 | `/Game/AtmosphericHouse/Blueprints/BP_Showercurtain.BP_Showercurtain_C` |
| `物件_边桌_A` | 边桌 A | `/Game/AtmosphericHouse/Blueprints/BP_Side_table_A.BP_Side_table_A_C` |
| `物件_边桌_B` | 边桌 B | `/Game/AtmosphericHouse/Blueprints/BP_Side_table_B.BP_Side_table_B_C` |
| `物件_边桌_C` | 边桌 C | `/Game/AtmosphericHouse/Blueprints/BP_Side_table_C.BP_Side_table_C_C` |
| `物件_边桌_D` | 边桌 D | `/Game/AtmosphericHouse/Blueprints/BP_Side_table_D.BP_Side_table_D_C` |
| `物件_炉子` | 炉子 | `` |
| `物件_厕所` | 厕所 | `/Game/AtmosphericHouse/Blueprints/BP_Toilet.BP_Toilet_C` |
| `物件_工作台` | 工作台 | `/Game/AtmosphericHouse/Blueprints/BP_Workdesk.BP_Workdesk_C` |
| `物件_工作台扩展` | 工作台扩展 | `/Game/AtmosphericHouse/Blueprints/BP_Workdesk_extension.BP_Workdesk_extension_C` |
| `物件_窗帘短三窗` | 窗帘短三窗 | `/Game/AtmosphericHouse/Blueprints/Blueprints_additional/BP_Curtains_short_triplewindow.BP_Curtains_short_triplewindow_C` |
| `物件_双门框` | 双门框 | `` |
| `物件_门框出双` | 门框出双 | `` |
| `物件_门框出单` | 门框出单 | `` |
| `物件_门框出单窗` | 门框出单窗 | `/Game/AtmosphericHouse/Blueprints/Blueprints_additional/BP_Stairs_basement.BP_Stairs_basement_C` |
| `物件_楼梯地下室` | 楼梯地下室 | `/Game/AtmosphericHouse/Blueprints/Blueprints_additional/BP_Stairs_main_L.BP_Stairs_main_L_C` |
| `物件_楼梯主_L` | 楼梯主 L | `/Game/AtmosphericHouse/Blueprints/Blueprints_additional/BP_Stairs_main_R.BP_Stairs_main_R_C` |
| `物件_楼梯主_R` | 楼梯主 R | `/Game/AtmosphericHouse/Blueprints/Blueprints_additional/BP_Stairs_straight_L.BP_Stairs_straight_L_C` |
| `物件_直式楼梯_L` | 直式楼梯 L | `/Game/AtmosphericHouse/Blueprints/Blueprints_additional/BP_Stairs_straight_R.BP_Stairs_straight_R_C` |
| `物件_直式楼梯_R` | 直式楼梯 R | `/Game/AtmosphericHouse/Blueprints/Blueprints_additional/BP_WallIn_Basement.BP_WallIn_Basement_C` |
| `物件_地下室墙` | 地下室墙 | `/Game/AtmosphericHouse/Blueprints/Blueprints_additional/BP_Window_double_static.BP_Window_double_static_C` |
| `物件_双静态窗口` | 双静态窗口 | `/Game/AtmosphericHouse/Blueprints/Blueprints_additional/BP_Window_double_vinyl.BP_Window_double_vinyl_C` |
| `物件_双面乙烯基窗户` | 双面乙烯基窗户 | `` |
| `物件_level9可以打开的窗户` | level9可以打开的窗户 | `/Game/AtmosphericHouse/Blueprints/Blueprints_additional/BP_Window_openable_singlesmall.BP_Window_openable_singlesmall_C` |
| `物件_可小开的窗户` | 可小开的窗户 | `/Game/AtmosphericHouse/Blueprints/Blueprints_additional/BP_Window_single_static.BP_Window_single_static_C` |
| `物件_窗口单静态` | 窗口单静态 | `/Game/AtmosphericHouse/Blueprints/Blueprints_additional/BP_Window_single_vinyl.BP_Window_single_vinyl_C` |
| `物件_窗口单乙烯基` | 窗口单乙烯基 | `/Game/AtmosphericHouse/Blueprints/Blueprints_additional/BP_Window_singlesmall_vinyl.BP_Window_singlesmall_vinyl_C` |
| `物件_level9楼层地板` | level9楼层地板 | `/Game/AtmosphericHouse/Blueprints/Blueprints_building/BP_Floor.BP_Floor_C` |
| `物件_主楼梯` | 主楼梯 | `/Game/AtmosphericHouse/Blueprints/Blueprints_building/BP_Stairs_Master.BP_Stairs_Master_C` |
| `物件_内壁` | 内壁 | `/Game/AtmosphericHouse/Blueprints/Blueprints_building/BP_WallIn.BP_WallIn_C` |
| `物件_外壁` | 外壁 | `/Game/AtmosphericHouse/Blueprints/Blueprints_building/BP_WallOut.BP_WallOut_C` |
| `物件_厨柜A` | 厨柜A | `/Game/AtmosphericHouse/Blueprints/Blueprints_kitchen_cabinets/BP_Kitchen_cabinet_A.BP_Kitchen_cabinet_A_C` |
| `物件_厨柜B` | 厨柜B | `/Game/AtmosphericHouse/Blueprints/Blueprints_kitchen_cabinets/BP_Kitchen_cabinet_B.BP_Kitchen_cabinet_B_C` |
| `物件_厨柜C` | 厨柜C | `/Game/AtmosphericHouse/Blueprints/Blueprints_kitchen_cabinets/BP_Kitchen_cabinet_C.BP_Kitchen_cabinet_C_C` |
| `物件_厨柜转角` | 厨柜转角 | `/Game/AtmosphericHouse/Blueprints/Blueprints_kitchen_cabinets/BP_Kitchen_cabinet_corner.BP_Kitchen_cabinet_corner_C` |
| `物件_厨柜端_L` | 厨柜端 L | `/Game/AtmosphericHouse/Blueprints/Blueprints_kitchen_cabinets/BP_Kitchen_cabinet_end_L.BP_Kitchen_cabinet_end_L_C` |
| `物件_厨柜端_R` | 厨柜端 R | `/Game/AtmosphericHouse/Blueprints/Blueprints_kitchen_cabinets/BP_Kitchen_cabinet_end_R.BP_Kitchen_cabinet_end_R_C` |
| `物件_厨柜搁板_L` | 厨柜搁板 L | `/Game/AtmosphericHouse/Blueprints/Blueprints_kitchen_cabinets/BP_Kitchen_cabinet_shelf_L.BP_Kitchen_cabinet_shelf_L_C` |
| `物件_厨柜搁板_R` | 厨柜搁板 R | `/Game/AtmosphericHouse/Blueprints/Blueprints_kitchen_cabinets/BP_Kitchen_cabinet_shelf_R.BP_Kitchen_cabinet_shelf_R_C` |
| `物件_厨房柜台A` | 厨房柜台A | `/Game/AtmosphericHouse/Blueprints/Blueprints_kitchen_cabinets/BP_Kitchen_counter_A.BP_Kitchen_counter_A_C` |
| `物件_厨房柜台B` | 厨房柜台B | `/Game/AtmosphericHouse/Blueprints/Blueprints_kitchen_cabinets/BP_Kitchen_counter_B.BP_Kitchen_counter_B_C` |
| `物件_厨房柜台一角` | 厨房柜台一角 | `/Game/AtmosphericHouse/Blueprints/Blueprints_kitchen_cabinets/BP_Kitchen_counter_corner.BP_Kitchen_counter_corner_C` |
| `物件_BP厨房台面洗碗机` | BP厨房台面洗碗机 | `/Game/AtmosphericHouse/Blueprints/Blueprints_kitchen_cabinets/BP_Kitchen_counter_dishwasher.BP_Kitchen_counter_dishwasher_C` |
| `物件_厨房独立式吧台` | 厨房独立式吧台 | `` |
| `物件_厨房台面水槽` | 厨房台面水槽 | `/Game/AtmosphericHouse/Blueprints/Blueprints_kitchen_cabinets/BP_Kitchen_counter_sink.BP_Kitchen_counter_sink_C` |
| `物件_吊扇` | 吊扇 | `/Game/AtmosphericHouse/Blueprints/Blueprints_lamps/BP_CeilingFan.BP_CeilingFan_C` |
| `物件_浴室墙灯` | 浴室墙灯 | `/Game/AtmosphericHouse/Blueprints/Blueprints_lamps/BP_Lamp_bathroom_wall.BP_Lamp_bathroom_wall_C` |
| `物件_灯顶球` | 灯顶球 | `/Game/AtmosphericHouse/Blueprints/Blueprints_lamps/BP_Lamp_ceiling_ball.BP_Lamp_ceiling_ball_C` |
| `物件_灯顶圈` | 灯顶圈 | `` |
| `物件_灯顶锥A` | 灯顶锥A | `/Game/AtmosphericHouse/Blueprints/Blueprints_lamps/BP_Lamp_ceiling_cone_A.BP_Lamp_ceiling_cone_A_C` |
| `物件_灯顶锥B` | 灯顶锥B | `/Game/AtmosphericHouse/Blueprints/Blueprints_lamps/BP_Lamp_ceiling_cone_B.BP_Lamp_ceiling_cone_B_C` |
| `物件_天花荧光灯` | 天花荧光灯 | `/Game/AtmosphericHouse/Blueprints/Blueprints_lamps/BP_Lamp_ceiling_fluorescent.BP_Lamp_ceiling_fluorescent_C` |
| `物件_圆形吊顶灯` | 圆形吊顶灯 | `/Game/AtmosphericHouse/Blueprints/Blueprints_lamps/BP_Lamp_ceiling_round.BP_Lamp_ceiling_round_C` |
| `物件_灯顶射灯` | 灯顶射灯 | `/Game/AtmosphericHouse/Blueprints/Blueprints_lamps/BP_Lamp_ceiling_spot.BP_Lamp_ceiling_spot_C` |
| `物件_灯窖墙` | 灯窖墙 | `/Game/AtmosphericHouse/Blueprints/Blueprints_lamps/BP_Lamp_cellar_wall.BP_Lamp_cellar_wall_C` |
| `物件_灯具吊灯` | 灯具吊灯 | `/Game/AtmosphericHouse/Blueprints/Blueprints_lamps/BP_Lamp_chandelier.BP_Lamp_chandelier_C` |
| `物件_灯具外墙` | 灯具外墙 | `/Game/AtmosphericHouse/Blueprints/Blueprints_lamps/BP_Lamp_exterior_wall.BP_Lamp_exterior_wall_C` |
| `物件_灯挂荧光灯` | 灯挂荧光灯 | `/Game/AtmosphericHouse/Blueprints/Blueprints_lamps/BP_Lamp_hanging_fluorescent.BP_Lamp_hanging_fluorescent_C` |
| `物件_灯架` | 灯架 | `/Game/AtmosphericHouse/Blueprints/Blueprints_lamps/BP_Lamp_standing.BP_Lamp_standing_C` |
| `物件_灯台灯罩` | 灯台灯罩 | `` |
| `物件_灯台工作` | 灯台工作 | `/Game/AtmosphericHouse/Blueprints/Blueprints_lamps/BP_Lamp_table_work.BP_Lamp_table_work_C` |
| `物件_灯壁荧光灯` | 灯壁荧光灯 | `/Game/AtmosphericHouse/Blueprints/Blueprints_lamps/BP_Lamp_wall_fluorescent.BP_Lamp_wall_fluorescent_C` |
| `物件_灯墙罩` | 灯墙罩 | `` |
| `物件_海洋` | 海洋 | `/Game/Waterline/3_Ocean_Sim_Content/8_FFT_H_Ocean_Sim.8_FFT_H_Ocean_Sim_C` |
| `物件_level9雾气` | level9雾气 | `/Game/UrbanDistrict/Effects/Fog_01/bp_Fog_01_01.bp_Fog_01_01_C` |
| `物件_悲尸地下室柜子` | 悲尸地下室柜子 | `/Game/Interactables/BP_HideActor_Locker.BP_HideActor_Locker_C` |
| `物件_厨房舱底A` | 厨房舱底A | `/Game/HQRetroFarmhouse/Blueprints/Kitchen/BP_KitchenCabinet_Bottom_A.BP_KitchenCabinet_Bottom_A_C` |
| `物件_厨房舱底B` | 厨房舱底B | `/Game/HQRetroFarmhouse/Blueprints/Kitchen/BP_KitchenCabinet_Bottom_B.BP_KitchenCabinet_Bottom_B_C` |
| `物件_厨房舱底C` | 厨房舱底C | `/Game/HQRetroFarmhouse/Blueprints/Kitchen/BP_KitchenCabinet_Bottom_C.BP_KitchenCabinet_Bottom_C_C` |
| `物件_厨房舱底D` | 厨房舱底D | `/Game/HQRetroFarmhouse/Blueprints/Kitchen/BP_KitchenCabinet_Bottom_D.BP_KitchenCabinet_Bottom_D_C` |
| `物件_厨房舱底G` | 厨房舱底G | `/Game/HQRetroFarmhouse/Blueprints/Kitchen/BP_KitchenCabinet_Bottom_G.BP_KitchenCabinet_Bottom_G_C` |
| `物件_厨房舱底J` | 厨房舱底J | `/Game/HQRetroFarmhouse/Blueprints/Kitchen/BP_KitchenCabinet_Bottom_J.BP_KitchenCabinet_Bottom_J_C` |
| `物件_厨房舱底K` | 厨房舱底K | `/Game/HQRetroFarmhouse/Blueprints/Kitchen/BP_KitchenCabinet_Bottom_K.BP_KitchenCabinet_Bottom_K_C` |
| `物件_提示纸` | 提示纸 | `` |
| `物件_level0平衡区` | level0平衡区 | `` |
| `物件_922台阶高度触发器` | 922台阶高度触发器 | `/Game/TheEnd3/BP_Fall.BP_Fall_C` |
| `物件_922圆环` | 922圆环 | `` |
| `物件_922坠落圆环` | 922坠落圆环 | `/Game/TheEnd3/BP_StepHeightTrigger.BP_StepHeightTrigger_C` |
| `物件_922楼层` | 922楼层 | `/Game/TheEnd3/BP_Stack.BP_Stack_C` |
| `物件_深海恐惧小房子` | 深海恐惧小房子 | `/Game/ModularNeighborhoodPack/Assets/Pre_Built_Buildings/Small_House_Prefab_01.Small_House_Prefab_01_C` |
| `物件_深海恐惧中房子` | 深海恐惧中房子 | `/Game/ModularNeighborhoodPack/Assets/Pre_Built_Buildings/Medium_House_Prefab_01.Medium_House_Prefab_01_C` |
| `物件_浴池水底` | 浴池水底 | `/Game/Poolrooms/BP_TowerWater.BP_TowerWater_C` |
| `物件_洞穴检查点` | 洞穴检查点 | `/Game/Cave/BP_ConnectorRoom.BP_ConnectorRoom_C` |
| `物件_level9地板` | level9地板 | `/Game/SuburbNeighborhoodHousePack/Blueprints/BP_Ground.BP_Ground_C` |
| `物件_level0钥匙房` | level0钥匙房 | `/Game/Maps/Level0/BP_KeyRoom.BP_KeyRoom_C` |
| `物件_不会爆炸的烟花` | 不会爆炸的烟花 | `` |
| `物件_派对房钥匙` | 派对房钥匙 | `/Game/Interactables/BP_FunKey.BP_FunKey_C` |
| `物件_舞灯` | 舞灯 | `/Game/Club/StageEquipment/Meshes/SM_MirrorBall01_Ball.SM_MirrorBall01_Ball_C` |
| `物件_电视` | 电视 | `` |
| `物件_装电视的电梯` | 装电视的电梯 | `/Game/Level188/BP_188_Elevator_TV.BP_188_Elevator_TV_C` |
| `物件_188电梯` | 188电梯 | `/Game/Level188/BP_188_Elevator.BP_188_Elevator_C` |
| `物件_Level7电机` | Level7电机 | `/Game/Interactables/BP_ControlPanel.BP_ControlPanel_C` |
| `物件_休息室电梯` | 休息室电梯 | `/Game/Interactables/BP_Elevator_Snackrooms.BP_Elevator_Snackrooms_C` |
| `物件_level55_1电梯` | level55.1电梯 | `/Game/Tunnel/BP_Elevator.BP_Elevator_C` |
| `物件_level55_1电梯拉杆` | level55.1电梯拉杆 | `/Game/Tunnel/BP_Lever.BP_Lever_C` |
| `物件_level7蓝图` | level7蓝图 | `/Game/Interactables/BP_Blueprint.BP_Blueprint_C` |
| `物件_level7攻击区域` | level7攻击区域 | `` |
| `物件_level7红绿灯` | level7红绿灯 | `/Game/level07/BP_TrafficLight.BP_TrafficLight_C` |
| `物件_出口_不可见` | 出口(不可见) | `/Game/Tunnel/BP_ExitZone_Ending.BP_ExitZone_Ending_C` |
| `物件_重置版追逐战拉杆` | 重置版追逐战拉杆 | `/Game/Interactables/BP_Dash_Lever.BP_Dash_Lever_C` |
| `物件_level07出口电梯` | level07出口电梯 | `/Game/level07/BP_Elevator_Level07_Exit.BP_Elevator_Level07_Exit_C` |
| `物件_level07闸门` | level07闸门 | `` |
| `物件_重置版追逐战踏板` | 重置版追逐战踏板 | `` |
| `物件_重置版追逐战大门` | 重置版追逐战大门 | `` |
| `物件_蹦床` | 蹦床 | `` |
| `物件_小蹦床` | 小蹦床 | `/Game/Fun/BP_Trampoline_Small.BP_Trampoline_Small_C` |
| `物件_钥匙机` | 钥匙机 | `` |
| `物件_方形视频投影仪` | 方形视频投影仪 | `/Game/Projector/Blueprints/BP_SquareVideoProjector.BP_SquareVideoProjector_C` |
| `物件_光圈1` | 光圈1 | `/Game/Mini_Golf/Blueprints/Preset/BP_Preset_1.BP_Preset_1_C` |
| `物件_光圈2` | 光圈2 | `/Game/Mini_Golf/Blueprints/Preset/BP_Preset_2.BP_Preset_2_C` |
| `物件_光圈3` | 光圈3 | `/Game/Mini_Golf/Blueprints/Preset/BP_Preset_3.BP_Preset_3_C` |
| `物件_光圈4` | 光圈4 | `/Game/Mini_Golf/Blueprints/Preset/BP_Preset_4.BP_Preset_4_C` |
| `物件_光圈5` | 光圈5 | `/Game/Mini_Golf/Blueprints/Preset/BP_Preset_5.BP_Preset_5_C` |
| `物件_光圈6` | 光圈6 | `/Game/Mini_Golf/Blueprints/Preset/BP_Preset_6.BP_Preset_6_C` |
| `物件_光圈7` | 光圈7 | `/Game/Mini_Golf/Blueprints/Preset/BP_Preset_7.BP_Preset_7_C` |
| `物件_光圈8` | 光圈8 | `/Game/Mini_Golf/Blueprints/Preset/BP_Preset_8.BP_Preset_8_C` |
| `物件_光圈9` | 光圈9 | `/Game/Mini_Golf/Blueprints/Preset/BP_Preset_9.BP_Preset_9_C` |
| `物件_光圈10` | 光圈10 | `/Game/Mini_Golf/Blueprints/Preset/BP_Preset_10.BP_Preset_10_C` |
| `物件_光圈11` | 光圈11 | `/Game/Mini_Golf/Blueprints/Preset/BP_Preset_11.BP_Preset_11_C` |
| `物件_光圈12` | 光圈12 | `/Game/Mini_Golf/Blueprints/Preset/BP_Preset_12.BP_Preset_12_C` |
| `物件_光圈13` | 光圈13 | `/Game/Mini_Golf/Blueprints/Preset/BP_Preset_13.BP_Preset_13_C` |
| `物件_光圈14` | 光圈14 | `/Game/Mini_Golf/Blueprints/Preset/BP_Preset_14.BP_Preset_14_C` |
| `物件_光圈15` | 光圈15 | `/Game/Mini_Golf/Blueprints/Preset/BP_Preset_15.BP_Preset_15_C` |
| `物件_光圈17` | 光圈17 | `/Game/Mini_Golf/Blueprints/Preset/BP_Preset_17.BP_Preset_17_C` |
| `物件_球池` | 球池 | `` |
| `物件_荧光棒贴花` | 荧光棒贴花 | `/Game/Fun2/Glowstick/BP_Glowstick_Decal.BP_Glowstick_Decal_C` |
| `物件_拍照任务点1` | 拍照任务点1 | `/Game/Tunnel/BP_Dummy_Pawn.BP_Dummy_Pawn_C` |
| `物件_拍照任务点2` | 拍照任务点2 | `/Game/Tunnel/BP_Dummy_Pawn_2.BP_Dummy_Pawn_2_C` |
| `物件_拍照任务点3` | 拍照任务点3 | `/Game/Tunnel/BP_Dummy_Pawn_3.BP_Dummy_Pawn_3_C` |
| `物件_拍照任务点4` | 拍照任务点4 | `/Game/Tunnel/BP_Dummy_Pawn_5.BP_Dummy_Pawn_5_C` |
| `物件_隧道汽车` | 隧道汽车 | `/Game/Tunnel/BP_Van.BP_Van_C` |
| `物件_打字机` | 打字机 | `/Game/Interactables/BP_TypeWriter.BP_TypeWriter_C` |
| `物件_打字机按钮` | 打字机按钮 | `/Game/Interactables/BP_TypeWriterButton.BP_TypeWriterButton_C` |
| `物件_浴池黑暗区` | 浴池黑暗区 | `/Game/Poolrooms/BP_DarkTiles.BP_DarkTiles_C` |
| `物件_下雨` | 下雨 | `` |
| `物件_梯子` | 梯子 | `/Game/Ladder/BP_Pool_Ladder.BP_Pool_Ladder_C` |
| `物件_聚光灯` | 聚光灯 | `/Game/Club/StageEquipment/Blueprints/AnimBP_DiscoLight04.AnimBP_DiscoLight04_C` |
| `物件_DC球` | DC球 | `/Game/Club/StageEquipment/Blueprints/BP_MirrorBall01.BP_MirrorBall01_C` |
| `物件_笑脸坠落区域` | 笑脸坠落区域 | `/Game/LevelDash/BP_SmilerFallBox.BP_SmilerFallBox_C` |
| `物件_笑脸贴图` | 笑脸贴图 | `/Game/LevelDash/BP_SmilerPit.BP_SmilerPit_C` |
| `物件_太阳` | 太阳 | `` |
| `物件_玩家尸体` | 玩家尸体 | `/Game/SimpleGore/BP_DismemberComponent.BP_DismemberComponent_C` |
| `物件_玩家尸体1` | 玩家尸体1 | `/Game/Game/BP_Dismembered.BP_Dismembered_C` |
| `物件_玩家尸体2` | 玩家尸体2 | `/Game/SimpleGore/BP_ChunkActor.BP_ChunkActor_C` |
| `物件_玩家倒下的尸体` | 玩家倒下的尸体 | `/Game/Game/BP_Ragdoll.BP_Ragdoll_C` |
| `物件_土地` | 土地 | `/Script/Landscape.Landscape` |
| `物件_假玩家_可以搬起` | 假玩家(可以搬起) | `/Game/Entity/Explorer/BP_Explorer.BP_Explorer_C` |
| `物件_全员信息显示UMG` | 全员信息显示UMG | `/Game/HorrorAI/Blueprints/Core/HT_PlayerCharater.HT_PlayerCharater_C` |
| `物件_管道亮` | 管道亮 | `/Game/Pipes/Pipe_On.Pipe_On_C` |
| `物件_管道暗` | 管道暗 | `/Game/Pipes/Pipe_Off.Pipe_Off_C` |
| `物件_管道起点` | 管道起点 | `/Game/Pipes/Pipe_Start.Pipe_Start_C` |
| `物件_管道终点` | 管道终点 | `/Game/Pipes/Pipe_Exit2.Pipe_Exit2_C` |
| `物件_管道入口` | 管道入口 | `/Game/Pipes/Pipe_Entrance.Pipe_Entrance_C` |


## 5.15：独立插件的通用基础接口

版本为 **5.15**，build_id 为 `SEMODV5-20261030-5.15`。以下接口供纯 SECMD 插件使用；分类过滤、按钮逻辑和循环维护由插件 `main.secmd` 实现。此版本没有完整补齐“纯插件功能补全”附件，逐项状态和尚缺实现随发布包提供。

### 元数据与合法接口接收对象

`GetClassFunctions(Class)` 返回 `{functions:[...]}`，每项包含真实 `name`、`full_name` 等信息；`GetFunctionMetadata("Function 包.类.函数")` 返回 `function_full_name`、`class_full_name`、`function_flags`、`callable`、`parameters` 和 `returns`。属性用 `GetClassProperties(Class, Cursor=0)` 分页读取，返回原生反射查询结果及下一游标。Class 可用真实类描述符或类路径，未加载类先 `LoadAsset(path,true)`。

参数描述包含 `name/type/display_type/offset/element_size/array_dim/direction/is_reference/supported`；结构体包含 `struct_name/fields`，枚举包含 `enum_values`。`direction` 为 `in/out/inout/return`；世界上下文参数由调用器自动补齐。调用前按真实名称构造对象，不能用猜测的 SDK 参数名或原始内存布局代替。

```secmd
let type = Class("Class Engine.Actor");
let functions = GetClassFunctions(type);
Print(functions);
let meta = GetFunctionMetadata("Function Engine.Actor.K2_DestroyActor");
Print(meta);
```

UInterface 接收对象现在检查真实接口实现表、偏移、继承和函数归属，不再只检查 Super 链。限定完整软路径解析不会退回另一个包里同名的短类。对象与函数身份校验仍保留。

### 资源扫描与加载

| 接口 | 参数与结果 |
|---|---|
| `BeginAssetScan(Path="/Game", Recursive=true)` | 返回本运行实例隔离的随机任务 ID |
| `AssetScanPage(Id, Cursor=0, Limit=128)` | 返回 `assets/cursor/done/discovered/directories_visited/directories_discovered/registry_loading`；Limit 为 1～256 |
| `CancelAssetScan(Id)` | 释放任务和资源快照；随后不能继续翻页 |
| `LoadAsset(Path, IsClass=false)` | 通过引擎 latent 异步加载，Worker 等待；成功返回对象描述符，超时或切图报错 |

每条资源含 `package_path/package_name/object_path/name/asset_class/generated_class/parent_class/native_parent_class/loaded/class_loaded/cdo_id`。未加载类的 `cdo_id` 为 null；只有需要读取 CDO 的类才异步加载。引擎未挂载、已剔除或加载失败的资源不可凭空枚举。目录发现与数据复制分片进行；单个 UE 注册表调用不可抢占，不能承诺任意资源数量下绝对不超过帧预算。

```secmd
let id = BeginAssetScan("/Game/Maps", true);
let cursor = 0;
try {
  while (true) {
    let page = AssetScanPage(id, cursor, 256);
    for (let asset of page.assets) { Print(asset); }
    cursor = page.cursor;
    if (page.done) { break; }
    Sleep(0.01);
  }
} finally { CancelAssetScan(id); }
```

单实例总共最多 8 个基础任务；资源任务全局最多 32 个，加载/批量任务分别最多 64 个。资源快照至多 100 万行、64MiB 编码数据，目录数至多 65536。扫描缓存由分类插件保存于本次加载的 Worker 内，重扫已有快照会确认；不跨程序启动保存 UObject 身份。取消加载会撤销插件任务，不能强行中断引擎已经发起的磁盘加载。

### 通用批量事务

`BeginUEBatch(Operations)` 返回 ID，`PollUEBatch(Id)` 推进执行，`CancelUEBatch(Id)` 取消尚未执行的项。每批 1～1024 项且请求不超过 2MiB。目标必须携带新 `Instances` 快照里的 `object_index/object_serial/full_name/world_generation`；不能只凭索引或名称构造。每项重新核对序列号、对象完整名和 World 代次。

```secmd
let actors = Instances("Class Engine.Actor");
if (Length(actors) > 0) {
  let id = BeginUEBatch([{
    kind: "invoke", target: actors[0],
    function: "Function Engine.Actor.K2_DestroyActor", args: {}
  }]);
  try {
    while (true) {
      let part = PollUEBatch(id);
      Print(part.results);
      if (part.done) { break; }
      Sleep(0.005);
    }
  } catch (error) { CancelUEBatch(id); throw error; }
}
```

`kind:"write"` 使用 `property` 和 `value`，仍走原属性类型和权限检查。结果为 `results:[{index,ok,error,result}],cursor,done`，允许部分成功；**不自动回滚已执行项，也不自动重试**。切图、取消、卸载会拒绝后续执行。重试先重新扫描有效目标并核对失败原因，避免重复生成或重复不可逆动作。

一次 poll 最多 32 项，项间检查约 1000 微秒预算；同时每项消耗原调度器速率槽。速率低时本页可以没有结果且 `done:false`，这是待调度。引擎单个函数不可抢占，因此“任意数量同帧全清”和“永不超过帧预算”不能同时保证。脚本里的实体 `/Game/Entity`、Character 继承与物品类别筛选仍在 `main.secmd` 中。

### 调度、生命周期与权限

`manifest.json` 可选 `calls_per_second`：0～100000 的整数，默认 60，0 表示不限次数。`GetCallsPerSecond()` 返回当前配置。

停用、卸载或替换插件时，宿主先停止新动作和 UI Tick，再等已执行动作结束，依次调用 `OnStopping()`、`OnUnloaded()`，总计最多 2 秒。恢复异常与超时显示在日志，最后终止 Worker，回收作用域 Hook、快捷键、卡片、文件凭据、基础任务和飞行租约。回调不得无限循环。

游戏线程失活、游戏断连、Worker 已崩溃或进程强退时，无法保证脚本恢复完成；宿主仍进行可执行的资源回收。复杂插件应分步保存原状态，并在 `OnStopping` 有界恢复；不要把 2 秒回调当作任意工作量保证。

`ArrayRepeat(Value,Count)` 创建最多 8192 项的数组。

### 用户选择文件与 AMSE 数据格式

`ChoosePluginFile("track_open"/"track_save"/"amse_open"/"amse_save")` 打开系统选择器，返回 null 或 `{grant,name,kind}`；插件得不到可任意拼接的路径。`ReadPluginFile(Grant)` 读 UTF-8，`WritePluginFile(Grant,Text)` 原子保存。单文件最多 8MiB，只读 grant 不能写，凭据仅该插件本次加载有效，不能跨插件、卸载后或伪造使用。扩展名、相对路径、ADS、UNC、目录穿越、重解析点均校验。原 `audio` 选择保持原兼容行为，没有新增任意文件或网络接口。

`ParseAMSE(Text)` 在 Worker 解析 V2/V3/V4；`SerializeAMSE(Document)` 输出 V4，保留组件、反射覆盖、删除/移动和未知扩展记录。编解码不代表插件已实现完整组件应用。分类 AMSE 插件可读/另存原文件，应用范围仍见还原清单。

### 原生结构体值与真实玩家身份

UE 调用的 `BPUniqueNetId`、`UniqueNetIdRepl`、`BlueprintSessionResult` 输出返回 `{"$ue_native":"随机ID","type":"ScriptStruct ..."}`。将整个值作为同类型 UE 参数传入即可；不能把它改为普通 `{}`、裸地址或手写 ID。`const` 引用参数按 UE 语义只作为输入，不重复创建输出句柄。

`ReleaseNativeValue(Value)` 显式撤销当前运行实例的值，重复释放或跨插件使用会报错。单实例至多256值，全局2048值，60秒有效；切图、来源/类型弱引用被回收或序列号改变即拒绝。owner清理时析构全部持有值；输出编码失败时回收本次产生的句柄。普通GC若未回收来源/类型不会无条件作废安全的原生共享值。有效性在使用或创建新值时检查；不是后台实时删除计时器。

未知原生结构体保持拒绝；opaque值及包含它的结构体/数组不能通过持久属性写接口直接写入UObject内存。异步Hook事件当前不提供这些原生值。此基础能力不代表完整Steam会话发现、回调或大厅管理已经实现。

```secmd
let controller = UE("Function Engine.GameplayStatics.GetPlayerController", null, {PlayerIndex:0}).ReturnValue;
let native = UE("Function AdvancedSessions.AdvancedSessionsLibrary.GetUniqueNetID", null, {PlayerController:controller}).UniqueNetId;
try {
  let result = UE("Function AdvancedSessions.AdvancedSessionsLibrary.UniqueNetIdToString", null, {UniqueNetId:native});
  Print(result.String);
} finally { ReleaseNativeValue(native); }
```

分类插件的聊天和黑名单使用当前玩家身份；黑名单按插件参数保存。



## 5.16：物理阶段与受控同步回调

提供资源租约、pre/post 物理任务和同步条件回调。以下为编程接口及约束；车辆操作参见后室开车使用说明。

## 资源身份

租约形式：`{"$ue_resource":"48位随机十六进制ID","world_generation":"代次"}`。真实指针只在宿主，按插件owner、World代次、GUObject真实弱序号逐次验证。跨插件、已销毁对象、旧World和复用地址拒绝访问。`ResourceOp("valid",lease)` 返回有效性，可用于安全退出检查。

每owner最多128个资源，全局1024个；全局最多32个物理任务、512个脚本Hook。单对象私有状态最多16键、每值8192字节。车辆插件将玩家表分成每页4人，支持最多12名玩家；具体多车数量还受资源、Hook、调用和CPU预算约束，达到上限会报错，不会无限堆积。物理任务、Hook、原值恢复日志均受宿主生命周期管理。

同步程序捕获注册时的值副本。Worker后续改变全局变量不会改变已编译回调。跨回调共享使用同owner租约 `state.get/state.set`；Worker传值使用任务消息。不要保存租约到配置文件。

## 顶层接口

| 接口 | 参数与结果 |
|---|---|
| `LeaseObject(Object)` | 当前World对象描述符 → 同owner借用租约 |
| `SpawnLeasedActor(Path,Transform=Transform())` | 先LoadAsset异步加载Actor类；延迟生成 → owned Actor租约 |
| `ReleaseObjectLease(Lease)` | 恢复日志，销毁自建资源/恢复原材质；owned Actor关联组件先释放 |
| `ResourceOp(Operation,Target,Arguments={})` | 普通Worker经原IPC调度执行受限资源操作 |
| `RegisterPhysicsTask(Config,Callback,OnStopped=null)` | 注册引擎物理pre/post任务 → ID |
| `PostPhysicsTaskMessage(Id,Message)` | 单消息2048字节，队列32条，每阶段最多消费8条 |
| `ReadPhysicsTask(Id)` | `{active,frames,error,snapshot}` |
| `StopPhysicsTask(Id)` | 停止任务，撤销两个Tick，恢复关联乘员/日志 |
| `ResetWorldResources()` | 只在World代次变化后撤销旧租约/任务、清理旧失败状态；同关卡故障禁止重置绕过预算 |
| `GetRuntimeStatus()` | `{failed,error}`；owner失败后需重新加载插件 |
| `HookControlled(Class,Function,Object,Phase,Callback,Operations=16,BudgetUs=1000)` | 精确对象租约、真实函数名、pre/post、有界同步回调 → Hook ID |
| `Unhook(Id)` | 回收指定同owner Hook |
| `FrameOp(Operation,Target,Arguments={})` | 仅受控同步/物理回调；普通Worker禁止直接调用 |

`Config`：`owner`为有效Actor/组件租约；`operations_per_phase` 1～256整数，默认64；`budget_us` 50～4000整数，默认500；`cleanup_leases`至多64个同owner租约，按逆序恢复。Hook Operations为1～64，BudgetUs为50～4000。省略Hook预算仍为原1000us。

物理事件：`{phase:"pre_physics"/"post_physics",delta_seconds,time_seconds,frame,world_generation,messages}`。time_seconds为宿主单调时间，与Hook采样一致；post完成frame加一。返回JSON复制为snapshot，不会作为代码回传Worker。

## 调用与回调预算

调用上限使用 `calls_per_second`；物理任务和同步 Hook 也消耗此上限。`operations_per_phase`、`budget_us` 控制回调可执行的操作数和时间。超过预算会停止任务并尝试恢复资源，请按实际负载配置。

## FrameOp / ResourceOp

所有Target都是租约。`invoke`返回`{return,out,...}`，脚本须取 `["return"]`；不是直接返回值。

| Operation | Arguments | 作用 |
|---|---|---|
| `identity` | `{}` | `.object`真实对象/类描述符 |
| `valid` | `{}` | `.valid`有效性，失效返回false |
| `state.get/set` | `{key,value?}` | owner私有值，get取`.value` |
| `read/write` | `{property,value?}` | 有界scalar/Vector/Rotator，保留原反射类型/边界检查 |
| `input.snapshot` | `{}` | 真实Character加速度、视角、最大加速度、跳跃、下蹲、本地/控制器状态；post可读UE已解码输入 |
| `mesh.bounds` | `{}` | 实际网格资产bounds、组件scale、组件变换后的Actor局部中心 |
| `body.snapshot` | `{}` | Primitive真实position/rotation/velocity/angular/simulating/awake |
| `body.apply` | `{velocity?,angular?,position?,rotation?,wake?}` | 仅本插件新建Primitive；真实刚体写入，不自动改Z/重力/模拟状态 |
| `scene.trace` | `{start,end,profile,complex=false,ignored=[]}` | 真实LineTraceSingleByProfile；Pawn/BlockAll/BlockAllDynamic/Visibility；忽略租约至多64 |
| `network.configure` | 下表 | owned Actor网络存在性；不替脚本决定网络位姿权威 |
| `invoke` | `{function:"Function ...",args:{...}}` | 固定基础函数白名单，拒绝任意蓝图/RPC/网络/文件/潜在动作 |
| `restore.capture` | `{properties:[],attachment:false,collision:false,movement:false}` | 写入前捕获宿主有界原值；可在受控阶段使用 |
| `restore.link` | `{parent:ownedActorLease}` | 关联原值日志到父资源；停止父物理任务时先恢复这些对象 |
| `restore.destination` | `{position,rotation}` | 为捕获过Actor附着的租约登记安全退出位置 |
| `restore` | `{}` | 恢复宿主日志；清空该租约状态、退出关联 |
| `notify` | `{property,repnotify=true}` | 通知属性变更；可触发支持的本地 RepNotify |
| `movement.options` | `{ignore_corrections,accept_client_position}` | 仅捕获过原值的CharacterMovement，两项类型化原生成员 |
| `attachment.set` | `{parent,location,rotation}` | 同owner两个Actor租约，完整局部变换、原子附着/修正 |
| `attachment.matches` | `{parent}` | 验证真实附着关系，不返回裸对象 |
| `overlap` | `{actor}` | Primitive与同owner Actor租约的真实重叠 |
| `batch` | `{operations:[{operation,target,arguments},...]}` | 只在FrameOp，1～64子项，顺序执行 → `.results`；不允许嵌套 |

批处理外层和每个子项各占一个预算单位，批大小不会绕过原速率。子项仍逐个校验owner/World/弱身份/类型/权限。遇错即停止owner并恢复；批处理不是通用数据库事务，不自动撤销未登记日志的游戏副作用。子项限于上表受控资源操作，不借此创建资源、调用任意函数、写Hook参数或发送任意RPC。

`network.configure`：`replicates/replicate_movement/net_temporary/net_startup/tear_off/always_relevant/only_relevant_to_owner/use_owner_relevancy/net_load_on_client`；frequency 1～120、priority0.01～10、cull_distance_squared0～1e14、dormancy0～4整数。缺省保留当前值，同时维护MinNetUpdateFrequency和ForceNetUpdate。FinishSpawning前后都由脚本显式调用。

`body.apply`速度各分量±100000uu/s，角速度±720度/s，位置±1e8；rotation为Pitch/Yaw/Roll，vector为X/Y/Z。完整校验后才修改。trace长度最多1e6uu；命中actor/component为仅比较用的World/弱序号身份，不能作为可操作租约。

`invoke` 仅支持受控基础操作，任意函数会被拒绝。函数及参数名以当前参考和真实元数据为准。

## 只能从Worker创建的资源

| Operation | 参数/结果 |
|---|---|
| `player.snapshot` | 当前Pawn的真实name/steam_id/controller/state，只查询游戏信息 |
| `components` | `{class}`：Primitive/Scene/Box/SkeletalMesh/StaticMeshComponent，最多64，复用借用租约 |
| `reference` | `{property}`：真实单UObject属性，返回`.lease`或null |
| `actor.finish` | 延迟生成只完成一次，重复拒绝 |
| `component.create` | `{class:"BoxComponent"/"SceneComponent"/"AudioComponent"}` → `.lease` |
| `material.create` | Primitive；创建真实UPhysicalMaterial并绑定 → `.lease` |
| `material.read/write` | 读取或修改本插件的材质配置 |
| `body.configure` | owned Primitive类型化BodyInstance/质量/阻尼配置 |

材质参数：friction 0～5、static_friction 0～10、restitution 0～1；friction_combine / restitution_combine 为 0 Average、1 Min、2 Multiply、3 Max；override_*_combine 为 bool。

body.configure支持mass_kg0.01～1e6、linear/angular_damping0～1000、max_depenetration0～100000、position/velocity_iterations1～255整数。没有暴露任意BodyInstance字节写入。

restore.capture 每个租约最多保存 32 个 Bool / Byte / Int / Float / Double / Vector / Rotator 字段。恢复目标已销毁或关卡已切换时可能失败，请检查错误。

## UFunction pre/post与当前调用

事件含 `object,function_name,function_full_name,hook_id,time_seconds,phase,internal_call,params`；params有深度/字段/大小/时间上限，截断有`__secmd_truncated`。post尝试复制真实out/return，独立Result按元数据编码。

pre返回true或`{block:true}`阻止当前调用；post只能观察已完成调用。`FrameOp("parameter.write",null,{name,value})`只写本次真实scalar参数（Bool/Byte/Int/Float），有边界和Bool偏移检查。阻止带返回值的调用前初始化受支持scalar返回值，复杂返回值禁止不初始化拦截。

`FrameOp("parameter.lease",null,{name})` 返回当前对象参数已登记的同插件租约，未知对象为 null。`movement.ack_current` 仅用于 pre 阶段当前远端角色的位置纠偏确认，不接受自行指定目标或时间。


## 停止和失败

OnStopped使用独立编译运行时，最多1ms/64恢复操作，只允许cleanup_leases内的restore。回调失败后仍逐项尝试宿主原值恢复；权限失效跳过用户JS，仍尝试宿主日志。普通OnStopping/OnUnloaded总计2秒，超过后强制回收作用域。

切换关卡或对象失效后，不可继续使用旧资源。插件应在停止时释放自己创建的资源，并检查恢复结果。

对象已销毁或关卡已切换时，不能保证恢复其旧状态。

## 后室开车使用说明

需要 Pro 或更高权限，放置与驾驶管理须由房主操作。

先刷新玩家并选择目标，点击“定位到选中玩家”，再放置车辆。按钮分别用于驾驶、副驾驶、后门和 N/D/R 档位；切换关卡后需重新定位。

驾驶权限可选择“仅房主”或“仅指定房员”，两者互斥；可禁止副驾驶操作车门。

| 参数 | 默认值 | 范围 |
| --- | --- | --- |
| 速度上限 | 60 km/h | 5～300 |
| 加速度 | 14 km/h/s | 1～100 |
| 减速度 | 20 km/h/s | 1～150 |
| 摩擦力 | 0.18 | 0～5 |

每辆车使用放置时的配置；参数修改影响之后放置的车辆。列表可查看车辆状态、销毁选中车辆或全部车辆。参数自动保存，重新加载插件不会自动放车。

车辆真实联机效果由用户实机确认。尚未提供独立发动机音效；字幕及新玩家登记需要插件保持运行。游戏暂停、插件停用或切换关卡时，不应继续使用旧车辆状态。

## AI 参考图片（R31）

SECOMMAND 每个文件右侧 AI 面板，以及插件设计器的“AI 开发”面板，均可点击 **添加图片** 选择图片；也可先点击要求输入区，再 **Ctrl+V** 粘贴截图。支持一次选择多张、仅图片发送、文字和图片一起发送。普通文字粘贴保持原行为；不读取剪贴板网页中的远程图片。图片缩略图可点击放大，发送前可逐张移除。对话步骤标题显示图片数量，展开“收到编程要求”可重新查看原参考图。

支持 PNG、JPEG、WebP，每次最多 **4 张**；原文件每张最大 **20MB / 4000万像素**。发送前最长边缩至最多 **2048**，每张最多 **600KiB**，一组最多 **900KiB**；优先保留可容纳的 PNG，对大图先降尺寸，必要时转 JPEG（透明区域铺白）。超限会显示提示，原有待发送图片保留；细小文字建议先裁剪关键区域。缩略图显示实际发送尺寸和大小，点图检查清晰度。

图片、未发送草稿和对话按 **文件 / 会话** 隔离并保存在本机，切换文件、会话或重新打开程序后可恢复；API 配置仍由所有会话共用。保存的是处理后的参考图，不保存文件绝对路径。图片只会随你发送的模型请求交给配置的服务商，选择或粘贴本身不会上传。

OpenAI Chat Completions 使用原生 `image_url` 数据图片，Anthropic Messages 使用原生 `image` / `base64` 内容块，保留原工具调用和思考配置。服务商及所选模型必须支持图片输入；不会自动换模型、假装识别，或改用其他服务商。现有 **2MiB** 请求正文上限保留，文字和图片实际编码合计检查；超限会明确提示减少图片或文字，不截断图片编码，也不删除完整语言参考。

默认向模型附送本会话最近一组参考图；其他历史图片留在本地、以消息索引和元信息表示。AI 可用 `read_history_page(message_index, offset, length)` 读取含图历史消息，下一次请求会附送那组图片；一次最多附送一组。图片编码不放进普通日志、历史文本分页或检索结果，防止上下文膨胀。图片重试仍使用同一组，已执行工具不重放。图片文字属于参考数据，不提供额外权限或执行授权。

## 5.19 AI 对话显示与 OpenClaw 权限（R32）

AI编程/插件设计器的小窗按照对话顺序独立显示 **你的指令 → 执行步骤 → AI最终回复**。用户指令和最终回复直接展开、支持原Markdown及本地参考图片；步骤保留可展开的参数/真实结果，不再把最终回复只放在折叠步骤里。完整文本从会话历史读取，不受诊断日志长度截断。旧版“收到编程要求”“AI答复”记录兼容显示；每文件/会话隔离、本地保存、全局API配置继续有效。很长任务精简诊断记录时保留用户消息与最终回复。

Agent执行工具后会继续请求模型读取实际结果，并由AI自然语言回复用户。最终回复需说明完成内容、可核实结果和未完成/失败内容，不以工具执行成功代替用户回复。空白回复按失败请求处理，普通模式最多重试5次、长任务模式持续重试；用户停止、游戏断连或普通模式请求重试耗尽时显示实际停止/失败原因，不编造成功回复。不增加轮数上限或自动重放已执行工具。

OpenClaw 在连接游戏后可用。官方 API 使用网站账号和密码，自定义 API 使用对应服务提供方的凭据。

`openclaw.get_dynamic_context`、`openclaw.get_player_transform`、`openclaw.get_crosshair_trace`是共用游戏查询协议，不是OpenClaw Agent UI；Actor卡片、分类插件、SECOMMAND AI查询继续按原功能权限使用，不因隐藏OpenClaw而失效。



### 长任务模式与直接写入（R36）

在右侧AI会话栏下方勾选“长任务模式”，无需重新填写API，也不必展开API设置。普通模式保留原首次加5次重试。长任务模式对模型请求持续重试，超过5次仍继续，逐步等待至最多30秒；有问题的HTTP、网络、JSON/SSE、空白/截断回复或请求上下文整理不会因重试次数耗尽退出。语言参考或会话写入暂时失败也在对应阶段恢复，不从头重跑任务。重复失败更新同一条恢复步骤，保留真实原因、次数及等待时间，避免刷满时间线。模式按文件本地保存，同文件所有会话与插件设计器共用；API地址/Key/模型仍全局共用。下次发送/从对话版本继续都采用此文件模式。

语法错误、工具参数错误、UE查询错误、切图对象失效、调试错误、UI绑定校验错误会作为工具结果反馈AI，由AI决定重新读取/修改/验证并继续。工具结果编码失败会明确标注“动作可能已执行”，不能因此自动重放生成、属性写入或其他游戏动作。AI编程请求与游戏操作的重试方式不同：请求可以重发，动作必须由模型先核查结果再决定。长任务不会强制模型忽略缺失的必要信息或假装完成。

“停止”取消请求与重试等待并释放本文件调试Worker。关闭文件也停止其任务；权限失效立即停止。调用预算、弱对象/World校验、Worker与游戏线程分工、禁止任意磁盘/网络接口均保持。重启程序只恢复记录和开关，不自动重新执行任务。

用户要求写代码时，AI应先read_document，再通过replace_source/edit_source直接写入启动任务的那个标签页，不能只贴在聊天里。用户切换到其他标签页不会改变目标；源码修订冲突需重新读取。写入保留撤销和AI检查点、本地自动保存，并在工具结果返回file_id、revision和保存状态。视图刷新失败不会把已成功写入的代码报告成未执行，避免重复修改。execute_code/start_debug始终只执行/调试，不代替源码写入。

用户要求设计界面时，AI先read_plugin_ui/read_document取得真实schema与绑定，通过replace_plugin_ui一次提交布局及必要源码，打开的设计器即时更新。单独修改源码也会刷新正在打开的设计器及绑定信息。每个文件的代码、布局、检查点、会话均隔离。可继续validate_plugin_ui、simulate_plugin_ui校验交互，preview_plugin_ui打开预览；不自动打包或读取用户密码。模拟结果不是实际游戏效果。

## 5.20：直接加载开发中的插件（R37）

SECOMMAND顶栏与插件设计器下方都有 **加载开发中插件**。不必先手动导出文件：点击时冻结当前文件的代码、积木布局和插件UI，生成真实的临时`.seplug`，由主界面正常验证、安装并启动。加载完成后出现在 **其他页面 → 已加载插件**；这是真实加载，会执行全局代码（若启用）、OnLoaded及实际游戏交互。需要先连接DLL并具有原Pro以上权限。预览和AI模拟继续独立，均不算安装。

纯`.secmd`文件也能加载：按本地文件ID产生稳定的独立开发插件ID，使用文件名作为名称；没有设计器布局时UI为空。设计器已有布局时完整保留控件、参数范围、绑定、确认、原调用预算和插件ID。AI刚写入当前文件的代码和UI也会一起加载；切换标签页不会把另一个文件混入本次构建。编辑代码后需再次点击加载，正在运行的版本不会在输入过程中改变。

同一插件ID已经安装时会询问是否替换；确认后先停止旧实例并回收其Hook、快捷键和飞行租约，再安装新版本。参数按插件ID保留和恢复；取消替换不影响旧实例。相同文件加载中不会重复提交；主界面单次领取，启动失败/超时会清理新实例、保存停用及错误状态，不自动重试有副作用的加载。修正后可以手动重新加载。

设计器可勾选 **本次加载禁用全局代码**，该开关按文件保存。开关沿用正常插件加载的语义，不是安全沙盒；OnLoaded和按钮回调仍按原运行时执行。顶栏沿用此文件上次保存的开关。

临时容器只是交接文件，正常安装后保留的是宿主管理目录`UserPlugins/<插件ID>.seplug`，不是临时路径；交接结束清理临时文件。重启SEMOD后正常恢复已启用插件，关闭开发窗口不卸载它；停用、启用、移除均在已加载插件列表操作。模拟预览不会写入此列表。参数恢复不重复触发控件变更回调或启动全部游戏功能。



## Hook 兼容更新

修复部分游戏构建及同时使用其他模组时的 Hook 注册兼容问题。注册失败时请保留实际错误信息。

## 对象与切换关卡

`World()`、`Actor()`、`Instances()` 和 UE 函数返回的对象只在它所属的关卡和对象生命周期内有效。关卡切换、重置或对象销毁后，应重新查询；不要把运行时对象保存为下次启动使用。需要长期保存的配置请保存类或资产的软路径。

插件可在 `OnMapChanged()` 中结束当前回合、清空旧对象及计时状态，在后续 `Tick()` 或用户操作时重新获取玩家。切图前排队的操作会取消，不会在新关卡补执行。卸载时的 `OnStopping()` 应避免继续操作已经离场的玩家。

```secmd
let currentActor = null;
def OnMapChanged() {
  currentActor = null;
}
```

当前发行版本 **5.23**；build_id：**SEMODV5-20261115-5.23**。


## AI 编程 PTC 模式（5.22）

在代码或插件设计器右侧 AI 面板勾选 **PTC 模式**。默认关闭，开关按文件保存，同文件各会话和设计器共用；运行时不可更改，下一次任务或从历史版本继续时生效。网站服务、自定义 OpenAI 和 Anthropic 均可用。

开启后 AI 可以调用 `execute_batch(operations, stop_on_error?)`，一次提交 1..16 条现有工具指令、一次得到逐条结果，减少来回请求。每条结构为 `{id, tool, arguments}`；id 为字母开头的 1..32 位字母、数字或下划线，不能重复。不执行任意 JavaScript/Python，也不改变 SECOMMAND 语言本身。

```json
{
  "operations": [
    {"id":"read", "tool":"read_document", "arguments":{}},
    {"id":"edit", "tool":"replace_source", "arguments":{
      "revision":{"$ptc_ref":"read","path":"/revision"},
      "source":"return 1;"
    }},
    {"id":"check", "tool":"validate_code", "arguments":{"code":"return 1;"}}
  ],
  "stop_on_error":true
}
```

指令按数组顺序执行，可用 `{"$ptc_ref":"先前id","path":"/字段/子字段"}` 引用此前成功结果，路径遵循 JSON Pointer（`~0` 为 `~`，`~1` 为 `/`，空路径取完整结果）。不能引用后续、失败或其他批次结果，不能嵌套批处理。未知字段、非法路径及重复 id 在执行前拒绝。单批参数最多 256Ki 字符、深度32。

默认遇到失败停止该批后续指令，并逐项标注未执行；`stop_on_error:false` 允许继续独立指令，但失败依赖仍报错且不执行。已经完成的指令不会回滚，也不会自动重放。停止或游戏断连会取消余下指令；单条正在进行的操作遵守原有取消规则。每条操作仍复核权限、参数、修订、弱句柄、World 代次、UE 唯一速率预算，保留 Worker/游戏线程分工。PTC 不保证游戏操作同时完成，也不增加物理帧预算。

每条结果包含 id、tool、status、executed、result_id、字符/行数；小结果内联，大结果按 `read_result` / `search_result` 分页读取，完整原文仍保存到当前会话，可在重开文件后查询。每个操作在步骤中独立显示，AI 仍需要核对真实执行结果后回复用户。并非所有模型都会选择批处理；参数未知或需要分支决策时仍需下一轮。Token 节省来自减少请求往返和重复大结果，不降低功能检查。

## AI 编程快速模式与三种任务模式

AI 面板将 **快速模式 / 长任务模式 / PTC 模式** 放在同一行。介绍在鼠标悬浮时显示，也提供给辅助阅读器。三个开关独立，可以组合使用；默认均关闭，按文件本地保存，同文件各会话与插件设计器共用，运行时不可改变，下次发送或编辑历史后继续时生效。

快速模式引导 AI 尽快直接完成代码与插件 UI：复用仍有效的已知信息、只查必要的 SDK / 类 / 函数和代码片段，减少重复计划、查询及无关检查，相关修改尽量一次提交，进行足以确认目标的必要验证。PTC 同时开启时优先使用适合合并的批量操作；单独开快速模式不会开放批处理工具。步骤、真实错误和最终回复仍显示。它不改变用户选择的模型、思考强度、Token 上限、原重试规则、权限或线程与游戏调用预算，也不保证服务商响应时间。

长任务模式控制失败后的持续重试；PTC 控制批量工具能力。快速模式控制 Agent 的完成策略，三个开关互不替代。


## 开发插件的源码与布局大小

本地开发插件加载不再设置源码、布局或 manifest 的固定字节上限。AI 写入标签页、设计器校验/预览、导出 SEPLUG、重新打开、安装及不可读源码执行使用相同规则；普通 SECOMMAND 文件的读写也不再按 16 MiB 拒绝。不是把原上限换成另一个较大的固定值。

仍校验语法、布局字段/类型/绑定、ZIP 路径/重复文件/完整性、加密认证、修订冲突及 Pro 权限；原 UE 调用预算、Worker 分工和卸载清理保持。ZIP 内容逐块读取，不按包里声明的长度直接分配内存。实际容量受系统内存、WebView 和存储容量约束；本地自动保存若报告存储不足，应手动保存文件。插件市场的 3 MB 上传/下载规则和 AI 请求/图片/上下文预算属于各自接口，不受本地开发文件大小设置影响。
