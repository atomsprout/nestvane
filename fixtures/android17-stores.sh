#!/system/bin/sh

# Run after every boot, as root: what the app stores that come with Nestvane (tools/add-store-apps.sh)
# need and would otherwise ask for one by one.
# F-Droid is installed once, as an ordinary app: until the person opens it, it stays stopped and costs a
# start nothing, which as a system app it did not. Removed by the person, it is not put back.
if [ "$(/system/bin/cmd settings get global nestvane_fdroid)" != "1" ]; then
    if ! /system/bin/cmd package path org.fdroid.fdroid > /dev/null 2>&1; then
        apk=/system/etc/nestvane/FDroid.apk
        /system/bin/cmd package install -S "$(/system/bin/stat -c %s "$apk")" < "$apk"
    fi
    /system/bin/cmd settings put global nestvane_fdroid 1
fi
# F-Droid may install the apps the person picks in it; Android still asks before each new app, and lets
# it update the apps it installed without asking.
/system/bin/cmd appops set org.fdroid.fdroid REQUEST_INSTALL_PACKAGES allow
# microG and Aurora Store are only there when the person has turned on Google services in the app's
# settings, after being told what that sends to Google (the runtime leaves them out otherwise).
# microG's two apps stand in for Google's, whose signatures they show only with this permission.
if /system/bin/cmd package path com.google.android.gms > /dev/null 2>&1; then
    for package in com.google.android.gms com.android.vending; do
        /system/bin/cmd package grant --user 0 "$package" android.permission.FAKE_PACKAGE_SIGNATURE
    done
    /system/bin/cmd appops set com.aurora.store REQUEST_INSTALL_PACKAGES allow
fi
