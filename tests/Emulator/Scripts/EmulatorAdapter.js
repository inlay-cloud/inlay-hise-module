namespace InlayEmulator {
    reg unlocker;
    reg eventSink;
    reg lastSnapshotJSON = "";
    reg observedStatus;
    reg activationCommand = "";
    reg browserCommand = "";
    const var activationRequests = [];
    const var accessRequests = [];

    inline function currentUser() {
        local user = unlocker.getCurrentUser();
        return isDefined(user) ? user : "";
    }

    inline function appUpdate() {
        local update = unlocker.getAppUpdate();
        if (!isDefined(update)) {
            return null;
        }
        return { version: update.version, url: update.url };
    }

    inline function publishSnapshot() {
        // The broadcaster's property can advance before its async listeners run.
        if (!isDefined(observedStatus) || observedStatus != unlocker.statusBroadcaster.status) {
            return;
        }

        local snapshot = {
            status: observedStatus,
            locked: unlocker.isLocked(),
            currentUser: currentUser(),
            appUpdate: appUpdate(),
        };

        local snapshotJSON = JSON.stringify(snapshot);
        if (snapshotJSON != lastSnapshotJSON) {
            lastSnapshotJSON = snapshotJSON;
            eventSink.changed(snapshot);
        }
    }

    inline function onStatus(status) {
        observedStatus = status;
        publishSnapshot();
    }

    inline function onActivationError(error) {
        if (isDefined(error) && error != "") {
            eventSink.error("activation");
        }
    }

    inline function onUnlockingError(error) {
        if (isDefined(error) && error != "") {
            eventSink.error("unlock");
        }
    }

    inline function onActivationResponse(status, response) {
        local request = activationRequests.shift();
        local callback = request.callback;
        browserCommand = request.commandId;
        callback(status, response);
        browserCommand = "";
    }

    inline function onAccessResponse(status, response) {
        local request = accessRequests.shift();
        local callback = request.callback;
        callback(status, response);
        if (request.refreshing) {
            if (status == 200) {
                publishSnapshot();
            } else {
                eventSink.error("refresh");
            }
        }
    }

    inline function configureUnlocker(instance, config, events) {
        local storageDir = FileSystem.fromAbsolutePath(config.storageDir);
        instance.inlayDir = storageDir;
        instance.idTokenFile = storageDir.getChildFile("id-token");
        instance.accessTokenFile = storageDir.getChildFile("access-token");
        instance.updateFile = storageDir.getChildFile("update.json");
        instance.skippedUpdateFile = storageDir.getChildFile("skipped-update.json");
        instance.expansionsDir = storageDir.createDirectory("expansions");
        instance.syncLockFile = storageDir.getChildFile("sync-lock.json");
        instance.activationEventFile = storageDir.getChildFile("activation-event.json");

        if (isDefined(config.deviceIDToUse) && config.deviceIDToUse != "") {
            instance.deviceID = config.deviceIDToUse;
            instance.tokenValidator.deviceID = config.deviceIDToUse;
        }

        instance.openWebsite = function [events](url) {
            var commandId = InlayEmulator.browserCommand;
            InlayEmulator.browserCommand = "";
            events.browser(url, commandId);
        };

        instance.serverAPI.emulatorOriginalApiPost = instance.serverAPI.apiPost;
        instance.serverAPI.apiPost = function(path, body, callback) {
            if (path != "app/auth/start") {
                this.emulatorOriginalApiPost(path, body, callback);
                return;
            }

            // HISE Server delivers HTTP callbacks in request order. Keep the ID per request
            // because HiseScript reuses a function object's captures on subsequent calls.
            InlayEmulator.activationRequests.push({
                commandId: InlayEmulator.activationCommand,
                callback: callback,
            });
            InlayEmulator.activationCommand = "";
            this.emulatorOriginalApiPost(path, body, InlayEmulator.onActivationResponse);
        };

        instance.scheduleRefreshCheck = function() {
            this.callWithDelay(250, function [this]() {
                this.checkRefresh();
            });
        };

        // Keep the original as an instance method so it still receives the Unlocker as this.
        instance.emulatorOriginalRequestAccess = instance.requestAccess;
        instance.requestAccess = function(idToken, callback) {
            InlayEmulator.accessRequests.push({
                callback: callback,
                refreshing: this.statusBroadcaster.status == InlayUnlocker.STATUS_UNLOCKED,
            });
            this.emulatorOriginalRequestAccess(idToken, InlayEmulator.onAccessResponse);
        };
    }

    inline function init(config, events) {
        eventSink = events;
        unlocker = InlayUnlocker.create({
            apiUrl: config.apiUrl,
            productId: config.productId,
            publicKey: config.publicKey,
        });
        configureUnlocker(unlocker, config, events);

        // The module listener updates locked before the adapter reads it.
        unlocker.statusBroadcaster.addListener(unlocker, { id: "inlayEmulatorStatus", priority: -1 }, onStatus);
        unlocker.activationErrBroadcaster.addListener(unlocker, "inlayEmulatorActivationError", onActivationError);
        unlocker.unlockingErrBroadcaster.addListener(unlocker, "inlayEmulatorUnlockingError", onUnlockingError);
        unlocker.startup();
        return InlayUnlocker.moduleVersion;
    }

    inline function invoke(method, commandId) {
        switch (method) {
            case "startup":
                unlocker.startup();
                publishSnapshot();
                return {};
            case "startActivation":
                activationCommand = commandId;
                unlocker.startActivation();
                activationCommand = "";
                return {};
            case "retryUnlocking":
                unlocker.retryUnlocking();
                return {};
            case "logout":
                unlocker.logout();
                return {};
            case "isLocked":
                return { locked: unlocker.isLocked() };
            case "getCurrentUser":
                return { currentUser: currentUser() };
            case "getAppUpdate":
                return { appUpdate: appUpdate() };
            case "skipCurrentAppUpdateVersion":
                unlocker.skipCurrentAppUpdateVersion();
                publishSnapshot();
                return {};
        }
    }
}

function initInlayEmulator(config, events) {
    return InlayEmulator.init(config, events);
}

function invokeInlayEmulator(method, commandId) {
    return InlayEmulator.invoke(method, commandId);
}
