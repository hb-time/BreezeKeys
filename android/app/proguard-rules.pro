# Shizuku instantiates UhidUserService reflectively inside its own app_process
# based UserService process: keep the class, its constructors and the AIDL stub.
-keep class com.codingme.wifihid.shizuku.UhidUserService { *; }
-keep class com.codingme.wifihid.shizuku.NativeBridge { *; }
-keep class com.codingme.wifihid.bridge.IUhidBridge { *; }
-keep class com.codingme.wifihid.bridge.IUhidBridge$Stub { *; }
-keep class com.codingme.wifihid.bridge.IUhidBridge$Stub$Proxy { *; }

# Shizuku API
-keep class rikka.shizuku.** { *; }
