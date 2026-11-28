# SECOMMAND 5.16 R22：通用物理阶段、调度生命周期与共享扫描

使用 `RegisterPhysicsTask` 注册物理阶段任务，通过资源租约与受支持的 `FrameOp` / `ResourceOp` 操作游戏对象。车辆界面用法见《后室开车使用说明》。

同步回调仅支持受控操作和有界计算，不允许 Sleep、文件、网络或动态执行。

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
| `ReadPhysicsTask(Id)` | 兼容 `{active,frames,error,snapshot}`，并返回下述生命周期、真实排队帧和阶段诊断 |
| `StopPhysicsTask(Id)` | 停止任务，撤销两个Tick，恢复关联乘员/日志 |
| `ResetWorldResources()` | 只在World代次变化后撤销旧租约/任务、清理旧失败状态；同关卡故障禁止重置绕过预算 |
| `GetRuntimeStatus()` | `{failed,error}`；owner失败后需重新加载插件 |
| `HookControlled(Class,Function,Object,Phase,Callback,Operations=16,BudgetUs=1000)` | 精确对象租约、真实函数名、pre/post、有界同步回调 → Hook ID |
| `Unhook(Id)` | 回收指定同owner Hook |
| `FrameOp(Operation,Target,Arguments={})` | 仅受控同步/物理回调；普通Worker禁止直接调用 |

`Config`：`owner`为有效Actor/组件租约；`operations_per_phase` 1～256整数，默认64；`budget_us` 50～4000整数，默认500；`cleanup_leases`至多64个同owner租约，按逆序恢复。Hook Operations为1～64，BudgetUs为50～4000。省略Hook预算仍为原1000us。

物理事件：`{phase:"pre_physics"/"post_physics",delta_seconds,time_seconds,frame,queue_frame,world_generation,messages}`。time_seconds为宿主单调时间，与Hook采样一致；post完成frame加一。queue_frame为引擎真实 uint32 排队帧，不能用frame或毫秒替代。返回JSON复制为snapshot，不会作为代码回传Worker。

## 任务状态与扫描

任务状态为 `registering`、`waiting_first_complete_frame`、`running`、`stopped`。`ReadPhysicsTask` 可查看 `state`、`registration_frame`、`activation_frame`、`pre_frame`、`cleanup_pending`、`world_generation` 和 `schedule`；失败时查看 `error`。

所有页面复用本次启动已完成的完整游戏类扫描；手动重扫需确认。重启程序后需重新扫描。

## 调用与回调预算

物理任务、同步 Hook 和普通调用共用 `calls_per_second` 上限。`operations_per_phase`、`budget_us` 控制回调操作数和时间；超过预算会停止任务并尝试恢复资源。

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

`invoke` 只支持参考中列出的受控基础函数，其他函数会被拒绝；参数以真实元数据为准。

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

材质参数：friction 0～5、static_friction 0～10、restitution 0～1；两项 combine 为 0 Average、1 Min、2 Multiply、3 Max；两项 override_*_combine 为 bool。

body.configure支持mass_kg0.01～1e6、linear/angular_damping0～1000、max_depenetration0～100000、position/velocity_iterations1～255整数。没有暴露任意BodyInstance字节写入。

restore.capture 每个租约最多保存 32 个 Bool / Byte / Int / Float / Double / Vector / Rotator 字段。恢复目标已销毁或关卡已切换时可能失败，请检查错误。

## UFunction pre/post与当前调用

事件含 `object,function_name,function_full_name,hook_id,time_seconds,phase,internal_call,params`；params有深度/字段/大小/时间上限，截断有`__secmd_truncated`。post尝试复制真实out/return，独立Result按元数据编码。

pre返回true或`{block:true}`阻止当前调用；post只能观察已完成调用。`FrameOp("parameter.write",null,{name,value})`只写本次真实scalar参数（Bool/Byte/Int/Float），有边界和Bool偏移检查。阻止带返回值的调用前初始化受支持scalar返回值，复杂返回值禁止不初始化拦截。

`FrameOp("parameter.lease",null,{name})` 返回当前对象参数已登记的同插件租约，未知对象为 null。`movement.ack_current` 仅用于 pre 阶段当前远端角色的位置纠偏确认，不接受自行指定目标或时间。


## 停止和失败

OnStopped使用独立编译运行时，最多1ms/64恢复操作，只允许cleanup_leases内的restore。回调失败后仍逐项尝试宿主原值恢复；权限失效跳过用户JS，仍尝试宿主日志。普通OnStopping/OnUnloaded总计2秒，超过后强制回收作用域。

插件应在停止时释放自建资源并检查恢复结果。切换关卡或对象失效后不可继续使用旧资源。

对象已销毁或关卡已切换时，不能保证恢复其旧状态。
