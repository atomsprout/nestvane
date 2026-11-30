#!/system/bin/sh

# Run after every boot, as root: what the app stores that come with Nestvane (tools/add-store-apps.sh)
# need and would otherwise ask for one by one.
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
