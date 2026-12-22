# BreezeKeys Control Terminal — R8 rules.
# Compose, CameraX and ZXing ship their own consumer rules.
# Keep the org.json accessors used by reflection-free code (no-op, documented for clarity).
-keepattributes *Annotation*, InnerClasses, EnclosingMethod, Signature
-dontwarn org.jetbrains.annotations.**
