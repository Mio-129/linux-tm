package com.termux.api.util;

import android.app.PendingIntent;
import android.content.Context;
import android.content.SharedPreferences;

import com.termux.shared.termux.TermuxConstants;
import com.termux.shared.termux.settings.preferences.TermuxPreferenceConstants.TERMUX_API_APP;

public class PluginUtils {

    /**
     * Try to get the next unique {@link PendingIntent} request code that isn't already being used by
     * the app and which would create a unique {@link PendingIntent} that doesn't conflict with that
     * of any other execution commands.
     *
     * @param context The {@link Context} for operations.
     * @return Returns the request code that should be safe to use.
     */
    public synchronized static int getLastPendingIntentRequestCode(final Context context) {
        if (context == null) return TERMUX_API_APP.DEFAULT_VALUE_KEY_LAST_PENDING_INTENT_REQUEST_CODE;

        SharedPreferences prefs = context.getSharedPreferences(
            TermuxConstants.TERMUX_API_DEFAULT_PREFERENCES_FILE_BASENAME_WITHOUT_EXTENSION, Context.MODE_PRIVATE);
        int lastPendingIntentRequestCode = prefs.getInt(
            TERMUX_API_APP.KEY_LAST_PENDING_INTENT_REQUEST_CODE,
            TERMUX_API_APP.DEFAULT_VALUE_KEY_LAST_PENDING_INTENT_REQUEST_CODE);

        int nextPendingIntentRequestCode = lastPendingIntentRequestCode + 1;

        if (nextPendingIntentRequestCode == Integer.MAX_VALUE || nextPendingIntentRequestCode < 0)
            nextPendingIntentRequestCode = TERMUX_API_APP.DEFAULT_VALUE_KEY_LAST_PENDING_INTENT_REQUEST_CODE;

        prefs.edit().putInt(TERMUX_API_APP.KEY_LAST_PENDING_INTENT_REQUEST_CODE, nextPendingIntentRequestCode).apply();
        return nextPendingIntentRequestCode;
    }

}
