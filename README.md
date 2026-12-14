# SocketIOClient-Unreal
Socket.IO client plugin for the Unreal Engine.

[![GitHub release](https://img.shields.io/github/release/getnamo/SocketIOClient-Unreal.svg)](https://github.com/getnamo/SocketIOClient-Unreal/releases)
[![Github All Releases](https://img.shields.io/github/downloads/getnamo/SocketIOClient-Unreal/total.svg)](https://github.com/getnamo/SocketIOClient-Unreal/releases)

[Socket.IO](http://socket.io/) is a performant real-time bi-directional communication library. There are two parts, the server written in node.js and the client typically javascript for the web. There are alternative client implementations and this repo uses the [C++11 client library](https://github.com/socketio/socket.io-client-cpp) ported to Unreal.

The client speaks [Socket.IO protocol 5](https://socket.io/docs/v4/socket-io-protocol/) over [Engine.IO 4](https://socket.io/docs/v4/engine-io-protocol/) using WebSocket or secure WebSocket. The server must allow WebSocket connections. Polling and WebTransport are unsupported.

The transport uses [WebSocket++ 0.8.2](https://github.com/zaphoyd/websocketpp/releases/tag/0.8.2), standalone Asio and RapidJSON. The private `WebSocketPPCompat` include adapts upstream headers to the existing `asio_sockio` namespace without Boost. SIOJson is originally forked from ufna's [VaRest](https://github.com/ufna/VaRest)

Need plain websockets instead of socket.io? See [Plain WebSocket Client](#plain-websocket-client).

Sending many small binary updates per tick? See [binary batching in C++, Blueprint and Node.js](#opt-in-binary-batches) and [when to batch video data](#video-and-other-large-streams).

[Unreal Forum Thread](https://forums.unrealengine.com/showthread.php?110680-Plugin-Socket-io-Client)

[Discord Server](https://discord.gg/qfJUyxaW4s)

Recommended socket.io server version: 3.0+

*Tip: This is a sizeable readme, quickly find your topic with ```Ctrl+F``` and a search term e.g. namespaces*

### Contribute! Current Main Issues:

Current platform issues:

* Xbox/PS platforms untested - see [issue 117](https://github.com/getnamo/SocketIOClient-Unreal/issues/117)

## Socket.IO Server Compatibility

Some features in later versions of this plugin are not supported by earlier versions of the Socket.IO server API. See the compatibility table below for more details

<table>
  <tr>
    <th rowspan="2">UE4 Socket.IO plugin version</th>
    <th colspan="2">Socket.IO server version</th>
  </tr>
  <tr>
    <td align="center">1.x / 2.x</td>
    <td align="center">3.x / 4.x</td>
  </tr>
  <tr>
    <td><a href="https://github.com/getnamo/SocketIOClient-Unreal/releases/tag/1.5.5">v1.5.5 and earlier</a></td>
    <td align="center">YES</td>
    <td align="center">NO</td>
  </tr>
  <tr>
    <td><a href="https://github.com/getnamo/SocketIOClient-Unreal/releases/tag/1.6.0">v1.6.0 and later</a></td>
    <td align="center">NO</td>
    <td align="center">YES</td>
  </tr>
</table>

## Quick Install & Setup ##

### Via Github Releases
 1. [Download Latest Release](https://github.com/getnamo/SocketIOClient-Unreal/releases)
 2. Create new or choose project.
 3. Browse to your project folder (typically found at Documents/Unreal Project/{Your Project Root})
 4. Copy *Plugins* folder into your Project root.
 5. Plugin should be now ready to use.
 
 ### Via Unreal Engine Marketplace (helps support plugin development and maintenance)
 
 Available at this link: [Socket.IO Client - Marketplace](https://www.unrealengine.com/marketplace/socket-io-client)

 ### Via Git clone

 1. Create new or choose project.
 2. Browse to your project folder (typically found at Documents/Unreal Project/{Your Project Root})
 3. Create a *Plugins* in your project root folder and use that path for step 4. command.
 4. Git clone. Repository uses submodules, so recommended command is:
 
```git clone https://github.com/getnamo/SocketIOClient-Unreal.git --recurse-submodules```

For an existing checkout, run `git submodule sync --recursive` and then `git submodule update --init --recursive` from the plugin directory after updating. The WebSocket++ submodule now follows the official repository at a pinned revision.

 5. Build your project (needs to be c++/mixed) and then the plugin will get built with it.

## Example Project - Chat

For an example project check out https://github.com/getnamo/SocketIOClient-Unreal-example which contains both server and client parts required to try out socket.io based chat, from Unreal to any other client and vice versa.

## How to use - BP Basics

Add the SocketIO Client Component to your blueprint actor of choice 

![IMG](http://i.imgur.com/lSkfHQ2.png)

By default the component will auto connect *on begin play* to your default address and port [http://localhost:3000](http://localhost:3000). You can change this default address to connect to your service instead as well as add any query/header or other URL parameters you need.

![IMG](https://i.imgur.com/qInVfuK.png)

If you want to connect at your own time, you change the default variable *Should Auto Connect* to false and then call *Connect* with your address

### Receiving an Event
There are three main ways to receive socket.io events.

#### Receive To Function
The recommended way is to bind an event directly to a function or custom event. E.g. receiving the event "chatMessage" with a String parameter.

![IMG](https://i.imgur.com/YHSf62f.png)

Keep in mind that you can have this be a proper function instead of a custom event

![IMG](https://i.imgur.com/QyItHsG.png)

For the receiving type, if it's known, you can specify the exact type (like String in the example above see https://github.com/getnamo/SocketIOClient-Unreal#emit-with-callback for supported signatures), or if you're not sure or it's a complex type (e.g. a struct) you set it to a SIOJsonValue and use functions to decode it (see https://github.com/getnamo/SocketIOClient-Unreal#decoding-responses for details)

![IMG](https://i.imgur.com/nNQTZ6j.png)

#### Receive To Delegate

The other recommended way (available since v2.2.0) is to bind your event directly to a delegate.

![IMG](https://i.imgur.com/3DWxDi1.png)

See https://github.com/getnamo/SocketIOClient-Unreal#decoding-responses for data conversion nodes from SIOJsonValues.

#### Receive To Generic Event

You can also receive an event to a generic unreal event. First you bind the socket.io event to the generic event.

![IMG](https://i.imgur.com/mizdErw.png)

and then you receive it and filter the results by checking against the Event Name.

![IMG](https://i.imgur.com/KVZaKGh.png)

### Sending data or Emitting Events to Server

If you want to send information to the server, emit events on the SocketIO Client Component, e.g. pressing M to emit a 'chat message' string

![IMG](http://i.imgur.com/nihMSPz.png)

### Note on Printing Json Value

A very common mistake is to drag from a ```SIOJsonValue``` to the print string for basic debug. By default the engine will pick ```Get Display Name```, this is incorrect as it will only print out the container objects engine name and nothing about the actual value. Instead you want to use either ```Encode Json``` or ```As String(SIOJson Value)```, either of the two will re-encode the value as a json string. Encode Json is also available for ```SIOJsonObject``` types.

![printing a value](https://i.imgur.com/1kwpBYS.png)

## Blueprint - Advanced

### Simple Json

You can formulate any *SIOJsonValue* directly in blueprint. Apart from native basic types which are supported directly via conversion and e.g. *Construct Json String Value*, you can construct *SIOJsonObject*s and fill their fields.

![IMG](http://i.imgur.com/PnxD6Ui.png)

Start with *Construct Json Object* then set any desired fields. In this instance we wanted to make the JSON *{"myString":"Hello"}* so we used *Set String Field* and then auto-convert the object into a message.

### Complex Json

By combining arrays and objects you can form almost any data type, nest away!

![IMG](http://i.imgur.com/lj07Jsw.png)

### Structs

The plugin supports making *SIOJsonValue*s from any unreal structs you make, including ones defined purely in blueprints!

An easy example of a familiar struct is the *Vector* type

![IMG](http://i.imgur.com/mPHOw0C.png)

But you can make a custom type and emit it or nest it inside other *SIOJsonValue*s which should make it easy to organize your data however you want it.

![IMG](http://i.imgur.com/czi0AIF.png)

### Binary

Socket.IO spec supports raw binary data types and these should be capable of being mixed in with other JSON types as usual. This plugin supports binaries as a first class citizen in blueprints and any arrays of bytes can be embedded and decoded in the chain as expected.

![IMG](http://i.imgur.com/PqxEJqI.png)

Since v1.2.6 binaries (byte arrays) are fully supported inside structs as well.

To send several byte arrays in one event, see [Pack Binary Batch and Unpack Binary Batch](#blueprint-example).

#### Binary to base64 string fallback (since v1.2.6)

If you encode a ```SIOJsonValue``` or ```SIOJsonObject``` to JSON string (i.e. not using socket.io protocol for transmission) then binaries will get encoded in base64. Conversely passing in a ```SIOJsonValue``` of string type for decoding into a binary target (e.g. ```Get Binary Field```) will attempt base64 decoding of that string to allow for non-socket.io protocol fallback. Keep in mind that base64 encoding has a 33% overhead (6/8 useful bits).

### Decoding Responses

There are many ways to decode your *SIOJsonValue* message, it all depends on your data setup. You can even decode your *JsonObject*s directly into structs, if the JSON structure has matching variable names.

![IMG](http://i.imgur.com/urAh2TH.png)

Make sure your server is sending the correct type of data, you should not be encoding your data into json strings on the server side if you want to decode them directly into objects in the Unreal side, send the objects as is and the socket.io protocol will handle serialization on both ends.

#### Json Object to Struct Example

Keep in mind that you need to match your json object names (case doesn't matter) and if you are using objects of objects, the sub-objects will need their own structs to build the full main struct. For example if we have the following json object:

```json
{
	"Title":
	{
		"Text":"Example",
		"Caption":"Used to guide developers"
	}
}
```

##### Defined Struct

Make a substruct for the _Title_ object with two string variables, _Text_ and _Caption_ matching your json object format.

![title substruct](https://i.imgur.com/1L8T4Tl.png)

and then make the main struct with the substruct and a member variable with the _Title_ property name to match your json.

![main struct](https://i.imgur.com/gcyDK1l.png)

##### Alternative Struct

If you know that you will have a set of properties of the same type (blueprints only support maps of same type), then you can use a Map property. In this example our title sub-object only has String:String type properties so we could use a String:String map named _Title_ instead of the sub-struct.

![alt struct](https://i.imgur.com/w6tttIh.png)

If you wish to mix types in an object, you will need to use defined structs as before.

##### Arrays of array
An Array of arrays is not supported in Unreal structs, a workaround is to use an array of structs that contains an array of the data type you want. The server side will need to adapt what it sends or you can decode using json fields.

### Conversion

Most primitive types have auto-conversion nodes to simplify your workflow. E.g. if you wanted to emit a float literal you can get a reference to your float and simply drag to the *message* parameter to auto-convert into a *SIOJsonValue*.

![IMG](http://i.imgur.com/4T79TUV.gif)

Supported auto-conversion

* Float
* Int
* Bool
* SIOJsonObject
* String *-technically supported but it will by default pick **Get Display Name** instead, use **As String** to get desired result*

### Emit with Callback

You can have a callback when, for example, you need an acknowledgement or if you're fetching data from the server. You can respond to this callback straight in your blueprint. Keep in mind that the server can only use the callback *once* per emit.

![IMG](http://i.imgur.com/Ed01Jq0.png)

Instead of using *Emit* you use *Emit With Callback* and by default the target is the calling blueprint so you can leave that parameter blank and simply type your function name e.g. *OnEcho* function.

![IMG](http://i.imgur.com/hXMXDd2.png)

If the function is missing or named incorrectly, your output log will warn you.

![IMG](http://i.imgur.com/PQinDYy.gif)

Your function expects a *SIOJsonValue* reference signature. By default this contains your first response value from you callback parameter. If your callback uses more than one parameter, make a second *SIOJsonValue* Input parameter which contains an array of all the responses.

Since 0.6.8, if you know your data type you can use that signature directly in your function name. E.g. if you're sending a callback with a float value you can make a function with the matching name and only one float parameter as your signature.

Supported Signatures:
- SIOJsonValue
- SIOJsonObject
- String
- Float
- Int
- Bool
- Byte Array

#### Emit With Graph Callback

Since v1.1.0 you can get results directly to your calling graph function. Use the ```Emit with Graph Callback``` method and simply drag off from the completed node to receive your result when your server uses the callback. This feature should be useful for fetching data from the server without breaking your graph flow.

![graph callback](https://i.imgur.com/CbFHxRj.png)

Limitations:
- Can only be used in Event Graphs (BP functions don't support latent actions)

#### Emit with Callback node.js server example

If you're unsure how the callbacks look like on the server side, here is a basic example:

```javascript
const io = require('socket.io')(http);

io.on('connection', (socket) => {
	
	//...

	socket.on('getData', (msg, callback) => {
		//let's say your data is an object
		let result = {};
	
		/* do something here to get your data */
		
		//callback with the results, this will call your bound function inside your blueprint
		callback(result);
	});
};
```

See https://socket.io/docs/server-api/#socket-on-eventName-callback for detailed API.

### Binding Events to Functions

Instead of using the event graph and comparing strings, you can bind an event directly to a function. The format to make the function is the same as [callbacks](https://github.com/getnamo/SocketIOClient-Unreal#emit-with-callback).

![IMG](http://i.imgur.com/7fA1qca.png)

#### Receiving Events on non-game thread

Since v1.1.0 use ```Bind Event to Function``` and change the thread override option to ```Use Network Thread```.

![](https://user-images.githubusercontent.com/542365/69472108-f95c1280-0d5a-11ea-9667-579b22d77ac3.png)

NB: You cannot make or destroy uobjects on non-gamethreads and be mindful of your access patterns across threads to ensure you don't get a race condition. See https://github.com/getnamo/SocketIOClient-Unreal#blueprint-multithreading for other types of threading utility.


### Namespaces

Before v1.2.3 you can only join namespaces via using ```Emit``` and ```Bind Event``` with a namespace specified. This will auto-join your namespace of choice upon calling either function.

![Example join emit](https://i.imgur.com/9rOy5Bp.png)

A good place to bind your namespace functions is using the dedicated namespace connected/disconnected events

![namespace events](https://i.imgur.com/ZyF41j4.png)

Below is an example of binding a namespace event when you've connected to it. Keep in mind you'd need to join the namespace for this event to get bound and you can bind it elsewhere e.g. on beginplay instead if preferred.

![namespace bind event](https://i.imgur.com/yWTOLB5.png)

Since v1.2.3 you can now also join and leave a namespace explicitly using ```Join Namespace``` and ```Leave Namespace``` functions.

![join and leave namespaces](https://i.imgur.com/bqBSp1q.png)

### Rooms

The Rooms functionality is solely based on server implementation, see Socket.IO api for details: https://socket.io/docs/v4/rooms/.

Generally speaking you can have some kind of event to emit to your server specifying the unreal client wants to join or leave a room and then the server would handle that request for you. If you wanted to emit a message to a specific user in a room you'd need a way to get a list of possible users (e.g. get the list on joining the room or via a callback). Then selecting a user from the list and passing their id along with desired data in an emit call to the server which would forward the data to the user in the room you've joined.

See [this basic tutorial](https://www.tutorialspoint.com/socket.io/socket.io_rooms.htm) for implementing rooms on the server.

### Complex Connect

You can fill the optional _Query_ and _Headers_ parameters to pass in e.g. your own headers for authentication. 

The input type for both fields is a _SIOJsonObject_ with purely string fields or leaving it empty for default.

Here's an example of constructing a single header  _X-Forwarded-Host: qnova.io_ and then connecting.

![connectwithheader](https://cloud.githubusercontent.com/assets/542365/25309683/63bfe26e-27cb-11e7-877e-0590e40605f3.PNG)

Since v2.3.0 you can also connect using a `SIOConnectParams` struct

![connectwithparams](https://user-images.githubusercontent.com/542365/164123044-88af7b36-36b2-4364-abe6-75c133d21e8a.png)

### Plugin Scoped Connection

If you want your connection to survive level transitions, you can tick the class default option Plugin Scoped Connection. Then if another component has the same plugin scoped id, it will re-use the same connection. Note that if this option is enabled the connection will not auto-disconnect on *End Play* and you will need to either manually disconnect or the connection will finally disconnect when the program exits.

![plugin scoped connection](https://i.imgur.com/lE8BHbN.png)

This does mean that you may not receive events during times your actor does not have a world (such as a level transition without using a persistent parent map to which the socket.io component actor belongs). If this doesn't work for you consider switching to C++ and using [FSocketIONative](https://github.com/getnamo/SocketIOClient-Unreal#c-fsocketionative), which doesn't doesn't depend on using an actor component.

### Statically Constructed SocketIOClient Component

Since v1.1.0 there is a BPFunctionLibrary method ```Construct SocketIOComponent``` which creates and correctly initializes the component in various execution contexts. This allows you to add and reference a SocketIOClient component inside a non-actor blueprint. Below is an example use pattern. It's important to save the result from the construct function into a member variable of your blueprint or the component will be garbage collected.

![static example](https://i.imgur.com/EX4anxd.png)

#### Note on Auto-connect

Game modes do have actor owners and will correctly respect ```bShouldAutoConnect```. The connection happens one tick after construction so you can disable the toggle and connect at own time.

Game Instances do *not* have actor owners and therefore cannot register and initialize the component. The only drawback is that you must manually connect. ```bShouldAutoConnect``` is disabled in this context.

#### Note on Emit with Graph Callback

Non actor-owners such as Game Instances cannot receive the graph callbacks due to invalid world context. This only affects this one callback method, other methods work as usual.

## TLS / SSL

TLS is supported for both C++ and BP if your platform supports OpenSSL (see https://github.com/getnamo/SocketIOClient-Unreal/blob/master/Source/SocketIOLib/SocketIOLib.Build.cs#L64 for currently supported platforms). Simply use a `https` or `wss` URL for host target and it will use TLS by default. You can also force TLS on any URL by using `bForceTLS` set to true. 

Gist with example node.js TLS server and instructions for self signing certificate for testing purposes: https://gist.github.com/getnamo/fe6c9574dc971066813fd291c363ee04

Connections use TLS 1.2 or newer.

#### Certificate verification

Set `bShouldVerifyTLSCertificate` to true to verify the server's certificate (false by default). The certificate chain is checked against the engine's CA bundle (`Engine/Content/Certificates`, a project can override it), the certificate has to match the url's host, and the engine's certificate pinning rules apply. A failed check is reported through `OnError` with the reason, e.g. `TLS certificate verification failed: certificate has expired`, and retried like any other failed connection attempt.

For a self-signed development server, leave verification off, or trust your test CA by pointing `DebuggingCertificatePath` under `[SSL]` in your Engine.ini to its PEM file.

## Plain WebSocket Client

Since v2.13.0 the plugin also has a plain websocket client, for servers that don't speak the socket.io protocol (e.g. a node.js `ws` server, or any other websocket API). It lives in its own modules (`WebSocketLib`, `WebSocketClient`) and only shares the json utilities (SIOJson) and CoreUtility with the socket.io side. See [issue 115](https://github.com/getnamo/SocketIOClient-Unreal/issues/115).

### Blueprint

Add a `WebSocketClientComponent` to an actor.

| | |
|---|---|
| Properties | `Url` (`ws://` or `wss://`), `Headers` (e.g. Authorization), `Protocols` (requested subprotocols), `bVerifyTLSCertificate`, `bShouldAutoConnect`, read-only `bIsConnected` and `ConnectedProtocol` |
| Functions | `Connect(Url)`, `Disconnect(StatusCode, Reason)`, `Send(String)`, `SendBinary(Bytes)`, `SendJson(SIOJsonValue)` |
| Events | `OnConnected(Protocol)`, `OnDisconnected(StatusCode, Reason, bWasClean)`, `OnConnectionError(Error)`, `OnMessage(String)`, `OnBinaryMessage(Bytes)`, `OnJsonMessage(SIOJsonValue)` |

- With `bShouldAutoConnect` (default true) it connects to `Url` on BeginPlay, default `ws://localhost:3000`.
- `OnJsonMessage` fires after `OnMessage` for text messages that are a JSON object or array. Messages are only parsed while it's bound. Use the usual SIOJson nodes to read the value.
- Status codes for `Disconnect` are `1000` (normal) or your own from `3000` to `4999`. A connection that drops without a close handshake reports `1006` with `bWasClean` false.
- Connecting again closes the previous connection without firing its events. Destroying the component closes it in the background.

### TLS

`wss://` urls use TLS 1.2+. With `bVerifyTLSCertificate` (default true) the server certificate is checked against the engine's CA bundle and the url's host name, and the engine's certificate pinning rules apply. A failed check reports the reason through `OnConnectionError`, e.g. `TLS handshake failed: certificate has expired`. Turn it off for self-signed development servers, or in C++ trust your own CA with `AdditionalCACertificatesPEM`.

### C++

Add `WebSocketClient` to your module's dependencies, then use the component's functions or the `FWebSocketNative` behind it (`Component->NativeClient`). It can also be used on its own:

```c++
#include "WebSocketNative.h"

TSharedPtr<FWebSocketNative> WebSocket = MakeShared<FWebSocketNative>();
WebSocket->Headers.Add(TEXT("Authorization"), TEXT("Bearer token"));

WebSocket->OnConnectedCallback = [](const FString& Protocol)
{
	UE_LOG(LogTemp, Log, TEXT("Connected"));
};
WebSocket->OnMessageCallback = [](const FString& Message)
{
	UE_LOG(LogTemp, Log, TEXT("Received: %s"), *Message);
};
WebSocket->OnJsonMessageCallback = [](const TSharedPtr<FJsonValue>& JsonValue)
{
	//text messages that are a JSON object or array
};
WebSocket->OnDisconnectedCallback = [](int32 StatusCode, const FString& Reason, bool bWasClean)
{
	UE_LOG(LogTemp, Log, TEXT("Disconnected: %d %s"), StatusCode, *Reason);
};

WebSocket->Connect(TEXT("wss://example.com/socket"));

//once connected
WebSocket->SendText(TEXT("hello"));
WebSocket->SendBinary(Bytes);
WebSocket->SendJson(JsonObject);
WebSocket->SendStruct(MyStruct);	//any USTRUCT, sent as a JSON object
```

Callbacks run on the game thread by default. Set `bCallbackOnGameThread = false` (before connecting) to get them on the network thread instead, e.g. for streaming data you process off the game thread.

## CoreUtility

Plugin contains the CoreUtility module with a variety of useful C++ and blueprint utilities.

#### CUFileComponent

Provides and easy way to save/load files to common project directories. Example usecase: Encode a received message to JSON and pass the bytes in to ```SaveBytesToFile``` to store your response.

See https://github.com/getnamo/SocketIOClient-Unreal/blob/master/Source/CoreUtility/Public/CUFileComponent.h for details.

#### CULambdaRunnable

A wrapper for simple multi-threading in C++. Used all over the plugin to handle threading with lambda captured scopes and simpler latent structs for bp calls. Below is an example of a call to a background thread and return to gamethread:

```c++
//Assuming you're in game thread
FCULambdaRunnable::RunLambdaOnBackGroundThread([]
{
	//Now you're in a background thread
	//... do some calculation and let's callback a result
	int SomeResult;
	FCULambdaRunnable::RunShortLambdaOnGameThread([SomeResult]
	{
		//You're back to the game thread
		//... display or do something with the result safely
	});
});
```

See https://github.com/getnamo/SocketIOClient-Unreal/blob/master/Source/CoreUtility/Public/CULambdaRunnable.h for full API.

For blueprint multi-threading see https://github.com/getnamo/SocketIOClient-Unreal#blueprint-multithreading.

#### CUMeasureTimer

Static string tagged measurement of durations. Useful for sprinkling your code with duration messages for optimization. CUBlueprintLibrary exposes this utility to blueprint.

See https://github.com/getnamo/SocketIOClient-Unreal/blob/master/Source/CoreUtility/Public/CUBlueprintLibrary.h for details.

#### CUBlueprintLibrary

Global blueprint utilities.
- Conversions: String<->Bytes, Texture2D<->Bytes, Opus<->Wav, Wav<->Soundwave
- Time string
- Unique ID
- Measurement timers based on CUMeasureTimer
- Blueprint multithreading calls

##### Blueprint Multithreading

Enables easy calling of blueprint functions on background threads and returning back to the game thread to deal with the results. This enables long running operations to not block the game thread while they work.

Two variants are available as of v1.2.8: ```Call Function On Thread``` and ```Call Function on Thread Graph Return```. Generally the latent variant is recommended for easier function chaining and it will always return on the game thread when finished.

In the example below we use the latent variant to call two background tasks in succession, return to read the result on the game thread and measure the overall time taken.

[![latent multithreading](https://i.imgur.com/ryORGF5.png)](https://i.imgur.com/G4ZPtyt.mp4)
(click image to see video of performance)

The first task prepares an array with a million floats, the second sums them up. This should take ~1 sec to run, but from the video above you can see that it doesn't block the game thread at all. We use class member variables to pass data between threads. It's important to only have one function modifying the same data at any time and you cannot make or destroy UObjects on background threads so it may be necessary to callback to the gamethread to do allocations if you use UObjects.

#### CUOpusCoder

Standalone opus coder that doesn't depend on the online subsystem. Useful for custom VOIP solutions.

See https://github.com/getnamo/SocketIOClient-Unreal/blob/master/Source/CoreUtility/Public/CUOpusCoder.h for details.

## How to use - C++

### Setup

To use the C++ code from the plugin add _SocketIOClient_, _SocketIOLib_, and _Json_ as dependency modules in your project build.cs. If you're using conversion methods you will also have to add _SIOJson_.

```c#
PublicDependencyModuleNames.AddRange(new string[] { "Core", "CoreUObject", "Engine", "InputCore", "SocketIOClient", "SocketIOLib", "Json", "SIOJson" });
```

This guide assumes you want to use the client component method. See the [_FSocketIONative_](https://github.com/getnamo/SocketIOClient-Unreal#c-fsocketionative) section for non-actor based C++ details.

```#include "SocketIOClientComponent.h"``` and add *USocketIoClientComponent* to your actor of choice via e.g. a UProperty

and *CreateDefaultSubobject* in your constructor

```c++
SIOClientComponent = CreateDefaultSubobject<USocketIOClientComponent>(TEXT("SocketIOClientComponent"));
```

or reference it from another component by getting it on begin play e.g.

```c++
SIOClientComponent = Cast<USocketIOClientComponent>(this->GetOwner()->GetComponentByClass(USocketIOClientComponent::StaticClass()));
if (!SIOClientComponent)
{
	UE_LOG(LogTemp, Warning, TEXT("No sister socket IO component found"));
	return;
}
else
{
	UE_LOG(LogTemp, Log, TEXT("Found SIOClientComponent: %s"), *SIOComponent->GetDesc());
}
```

### Connect / Disconnect

To connect simply change your address, the component will auto-connect on component initialization.


```c++
USocketIOClientComponent* SIOClientComponent; //get a reference or add as subobject in your actor

//the component will autoconnect, but you may wish to change the url before it does that via
SIOClientComponent->AddressAndPort = TEXT("http://127.0.0.1:3000"); //change your address
```

You can also connect at your own time by disabling auto-connect and connecting either to the default address or a custom one

```c++
//you can also disable auto connect and connect it at your own time via
SIOClientComponent->ShouldAutoConnect = false;
SIOClientComponent->Connect(); 

//You can also easily disconnect at some point, reconnect to another address
SIOClientComponent->Disconnect();
SIOClientComponent->Connect(TEXT("http://127.0.0.1:3000"));
```

### Receiving Events

To receive events call _OnNativeEvent_ and pass in your expected event name and callback lambda or function with ```void(const FString&, const TSharedPtr<FJsonValue>&)``` signature. Optionally pass in another FString to specify namespace, omit if not using a namespace (default ```TEXT("/")```). 

```c++
SIOClientComponent->OnNativeEvent(TEXT("MyEvent"), [](const FString& Event, const TSharedPtr<FJsonValue>& Message)
{
	//Called when the event is received. We can e.g. log what we got
	UE_LOG(LogTemp, Log, TEXT("Received: %s"), *USIOJConvert::ToJsonString(Message));
});
```

Message parameter is a [FJsonValue](http://api.unrealengine.com/INT/API/Runtime/Json/Dom/FJsonValue/), if you have a complex message you'll most commonly want to decode it into a [FJsonObject](http://api.unrealengine.com/INT/API/Runtime/Json/Dom/FJsonObject/) via ```AsObject()```.

Note that this is equivalent to the blueprint ```BindEventToFunction``` function and should be typically called once e.g. on beginplay.

### Emitting Events

In C++ you can use *EmitNative*, *EmitRaw*, or *EmitRawBinary*. *EmitNative* is fully overloaded and expects all kinds of native Unreal data types and is the recommended method.

#### String

Emit an FString (or TEXT() macro).

```c++
SIOClientComponent->EmitNative(TEXT("nativeTest"), TEXT("hi"));
```

#### Number

Emit a double

```c++
SIOClientComponent->EmitNative(TEXT("nativeTest"), -3.5f);
```

#### Boolean

Emit a raw boolean

```c++
SIOClientComponent->EmitNative(TEXT("nativeTest"), true);
```

#### Binary or raw data

Emit raw data via a TArray<uint8>

```c++
TArray<uint8> Buffer;	//null terminated 'Hi!'
Buffer.Add(0x48);
Buffer.Add(0x69);
Buffer.Add(0x21);
Buffer.Add(0x00);

SIOClientComponent->EmitNative(TEXT("nativeTest"), Buffer);
```

or

```c++
SIOComponent->EmitRawBinary(TEXT("myBinarySendEvent"), Buffer.GetData(), Buffer.Num());
```

#### FJsonObject - Simple

Option 1 - Shorthand

```c++
//Basic one field object e.g. {"myKey":"myValue"}
auto JsonObject = USIOJConvert::MakeJsonObject();								
JsonObject->SetStringField(TEXT("myKey"), TEXT("myValue"));

SIOClientComponent->EmitNative(TEXT("nativeTest"), JsonObject);
```

Option 2 - Standard

```c++
TSharedPtr<FJsonObject> JsonObject = MakeShareable(new FJsonObject);	
```

#### FJsonObject - Complex Example

A nested example using various methods

```c++
//All types, nested
TSharedPtr<FJsonObject> JsonObject = MakeShareable(new FJsonObject);						//make object option2
JsonObject->SetBoolField(TEXT("myBool"), false);
JsonObject->SetStringField(TEXT("myString"), TEXT("Socket.io is easy"));
JsonObject->SetNumberField(TEXT("myNumber"), 9001);

JsonObject->SetField(TEXT("myBinary1"), USIOJConvert::ToJsonValue(Buffer));				//binary option1 - shorthand
JsonObject->SetField(TEXT("myBinary2"), MakeShareable(new FJsonValueBinary(Buffer)));	//binary option2

JsonObject->SetArrayField(TEXT("myArray"), ArrayValue);
JsonObject->SetObjectField(TEXT("myNestedObject"), SmallObject);

SIOClientComponent->EmitNative(TEXT("nativeTest"), JsonObject);
```

#### Callback Example

Below is an example of emitting a simple object with the server using the passed in callback to return a response or acknowledgement.

```c++	
//Make an object {"myKey":"myValue"}
TSharedPtr<FJsonObject> JsonObject = MakeShareable(new FJsonObject);
JsonObject->SetStringField(TEXT("myKey"), TEXT("myValue"));

//Show what we emitted
UE_LOG(LogTemp, Log, TEXT("1) Made a simple object and emitted: %s"), *USIOJConvert::ToJsonString(JsonObject));

//Emit event "callbackTest" expecting an echo callback with the object we sent
SIOClientComponent->EmitNative(TEXT("callbackTest"), JsonObject, [&](auto Response)
{
	//Response is an array of JsonValues, in our case we expect an object response, grab first element as an object.
	auto Message = Response[0]->AsObject();

	//Show what we received
	UE_LOG(LogTemp, Log, TEXT("2) Received a response: %s"), *USIOJConvert::ToJsonString(Message));
});
```

#### UStruct

Plugin supports automatic conversion to/from UStructs, below is an example of a struct roundtrip, being in Json format on the server side.

```c++
USTRUCT()
struct FTestCppStruct
{
	GENERATED_BODY()

	UPROPERTY()
	int32 Index;

	UPROPERTY()
	float SomeNumber;

	UPROPERTY()
	FString Name;
};
```

```c++
//Set your struct variables
FTestCppStruct TestStruct;
TestStruct.Name = TEXT("George");
TestStruct.Index = 5;
TestStruct.SomeNumber = 5.123f;

SIOClientComponent->EmitNative(TEXT("callbackTest"),  FTestCppStruct::StaticStruct(), &TestStruct, [&](auto Response)
{
	auto Message = Response[0]->AsObject();

	//Show what we received
	UE_LOG(LogTemp, Log, TEXT("Received a response: %s"), *USIOJConvert::ToJsonString(Message));

	//Set our second struct to the new values
	USIOJConvert::JsonObjectToUStruct(Message, FTestCppStruct::StaticStruct(), &MemberStruct);

	//Show that struct
	UE_LOG(LogTemp, Log, TEXT("Our received member name is now: %s"), *MemberStruct.Name);
});
```

## C++ FSocketIONative

If you do not wish to use Unreal AActors or UObjects, you can use the native base class [FSocketIONative](https://github.com/getnamo/SocketIOClient-Unreal/blob/master/Source/SocketIOClient/Public/SocketIONative.h). Please see the class header for API. It generally follows a similar pattern to ```USocketIOClientComponent``` with the exception of native callbacks which you can for example see in use here: https://github.com/getnamo/SocketIOClient-Unreal/blob/master/Source/SocketIOClient/Private/SocketIOClientComponent.cpp#L81

### Example FSocketIONative Custom Game Instance

SIOTestGameInstance.h
```c++
#include "CoreMinimal.h"
#include "Engine/GameInstance.h"
#include "SocketIONative.h"
#include "SIOTestGameInstance.generated.h"
UCLASS()
class SIOCLIENT_API USIOTestGameInstance : public UGameInstance
{
	GENERATED_BODY()

	virtual void Init() override;
	virtual void Shutdown() override;
	
	TSharedPtr<FSocketIONative> Socket;
};
```
SIOTestGameInstance.cpp
```c++
#include "SIOTestGameInstance.h"
#include "SocketIOClient.h"
void USIOTestGameInstance::Init()
{
	Super::Init();

	Socket= ISocketIOClientModule::Get().NewValidNativePointer();
	
	Socket->Connect(TEXT("http://127.0.0.1:3000"));

	Socket->OnEvent(TEXT("MyEvent"), [this](const FString& Event, const TSharedPtr<FJsonValue>& Message)
		{
			UE_LOG(LogTemp, Log, TEXT("Received: %s"), *USIOJConvert::ToJsonString(Message));
		});

	Socket->Emit(TEXT("MyEmit"), TEXT("hi"));
}

void USIOTestGameInstance::Shutdown()
{
	Super::Shutdown();

	if (Socket.IsValid())
	{
		ISocketIOClientModule::Get().ReleaseNativePointer(Socket);
		Socket = nullptr;
	}
}
```

## High-rate events in C++

`Emit` retains its offline queue. For replaceable updates, use `FSocketIONative::TryEmit` with a byte budget. It returns false if the namespace is disconnected, the budget is nonpositive or queued and locally outstanding encoded bytes would exceed the budget. A successful return means the event was queued. It provides no delivery confirmation, retries or ACK callback.

```cpp
// Client is an FSocketIONative reference. Snapshot is a TSharedPtr<FJsonValue>.
if (!Client.TryEmit(TEXT("snapshot"), Snapshot, 256 * 1024))
{
    // Keep the newest state locally and try again on a later tick.
}
const auto Stats = Client.GetQueueStats();
```

For an existing namespace, `queued_bytes`, `queued_events` and `oldest_ms` measure encoded packets waiting for the network thread across that connection. `writing_bytes` counts encoded payloads handed to WebSocket++ until the local asynchronous write completes. The admission budget includes `queued_bytes + writing_bytes`. It excludes framing, OS buffers and outstanding replies. `offline_events` and `pending_acks` apply to the selected namespace. A missing namespace returns zeroes. Track your own count of unacknowledged requests when bounding work at the peer. Pending callbacks for a lost session are released on disconnect. There is no independent ACK deadline while connected.

Use `OnRawEvent` with `get_binary()` for shared immutable binary storage. Retain the returned shared pointer for as long as you need the bytes. Treat shared outgoing buffers as immutable after handing them to `EmitRaw`. The TArray overloads keep their owning behavior. Game-thread callbacks drain in FIFO order, up to 64 per task. More than one task may run per frame.

For binary events, the network-thread `OnRawBinaryEvent` buffer is borrowed for the duration of the callback. Copy the bytes if you need them later. Each listener reuses up to 256 KiB of array capacity. Game-thread deliveries have independent storage. The Socket.IO client read buffer is 258 KiB per connection. The standalone WebSocket client retains its 64 KiB plus 512 byte buffer. The transport can still receive larger frames across multiple reads.

The transport waits for Engine.IO OPEN before reporting a connection. The handshake timeout is 20 seconds. After OPEN, the watchdog uses the server's ping interval plus timeout. Inbound binary reconstruction allows up to 10 attachments, 32,000,000 bytes including the header and 30 seconds from the header. Exceeding these bounds closes the transport. Split larger events at the application layer.

### Opt-in binary batches

Use a batch when several byte arrays are ready together and the receiver needs to know where each one ends. For example, you can send 16 player updates from one game tick in a single Socket.IO event. The receiver gets one callback with 16 records in the original order. This saves event and callback overhead. The bytes themselves are uncompressed.

| Use case | What to send together | When to send |
|---|---|---|
| Multiplayer movement | One record per actor, including its ID and transform | At the end of the simulation tick |
| Sensor telemetry | Readings from multiple devices, each with its sensor ID | When the current sample group is ready |
| Camera preview | Frame metadata and the encoded image, or several encoded tiles from the same frame | As soon as that frame is ready |

Use a dedicated event name that both ends agree to decode as a batch. Ordinary Socket.IO events keep their existing format. Use individual events for commands that need separate acknowledgements.

#### Node.js echo server

This example sends two sensor readings in one `readings` event. Each record contains two bytes, a sensor ID and a reading. The server prints both records and echoes the batch to the sender.

Copy [binary-batch.cjs](Examples/binary-batch.cjs) into a new folder. Save the following as `server.cjs` beside it.

~~~js
const http = require('node:http');
const { Server } = require('socket.io');
const { decodeBinaryBatch } = require('./binary-batch.cjs');
const server = http.createServer();
const io = new Server(server);

io.on('connection', socket => {
    socket.on('readings', bytes => {
        const records = decodeBinaryBatch(bytes);
        if (!records || records.some(record => record.length !== 2)) return;

        for (const [id, value] of records) {
            console.log(`Sensor ${id} = ${value}`);
        }
        socket.emit('readings', bytes);
    });
});
server.listen(3000, '127.0.0.1');
~~~

Run these commands in that folder and leave the server running.

~~~sh
npm install socket.io@4
node server.cjs
~~~

The server can echo the original Buffer because the records are unchanged. If you modify the records, use `encodeBinaryBatch(records)` from the same module and check for a `null` result before emitting.

#### C++ example

Connect an [FSocketIONative client](#example-fsocketionative-custom-game-instance) to `http://127.0.0.1:3000`. With `SocketIONative.h` included, call this function once with your connected client, for example `SendTestReadings(*Socket)`. For repeated sends, register the listener once during setup and repeat only the send step.

~~~cpp
void SendTestReadings(FSocketIONative& Client)
{
    Client.OnBinaryBatch(TEXT("readings"), [](const FString&, FSIOBinaryBatch::FRecords Records)
    {
        for (auto Record : Records)
        {
            if (Record.Num() != 2) continue;
            UE_LOG(LogTemp, Log, TEXT("Sensor %d = %d"), int32(Record[0]), int32(Record[1]));
        }
    }, TEXT("/"), USE_GAME_THREAD);

    const TArray<uint8> First = {1, 42};
    const TArray<uint8> Second = {2, 87};
    TArray<TConstArrayView<uint8>> Records;
    Records.Emplace(First);
    Records.Emplace(Second);
    if (!Client.EmitBinaryBatch(TEXT("readings"), Records))
    {
        UE_LOG(LogTemp, Warning, TEXT("Invalid batch size or record count"));
    }
}
~~~

You should see `Sensor 1 = 42` followed by `Sensor 2 = 87` in both the server console and Unreal Output Log. The two-byte layout is specific to this example. The batch format supports records of different lengths.

`EmitBinaryBatch` copies the records during the call. `OnBinaryBatch` receives borrowed views. Copy any bytes you need after the callback returns. Register the listener after choosing the TLS mode. It accepts the same namespace and thread options as `OnRawEvent`.

#### Blueprint example

Use the same server and connect your SocketIOClient component to `http://127.0.0.1:3000`.

1. [Bind the event](#receive-to-function) `readings` to a function with an **SIOJsonValue** input. Pass the input through **As Binary** into **Unpack Binary Batch**.
2. On success, use **For Each Loop** on the returned records. Break each **SIO Binary Record** to access its **Bytes** array. Blueprint receives owned arrays.
3. To send, make two **SIO Binary Record** structs with **Bytes** set to `[1, 42]` and `[2, 87]`. Use **Make Array** to feed both structs into **Pack Binary Batch**.
4. Branch on the return value. On success, pass **Payload** through **Construct Json Binary Value** into **Emit** with event name `readings`. The listener should receive the two original arrays in order.

#### Video and other large streams

For a camera preview with one JPEG per frame, send the JPEG directly with `Client.Emit(TEXT("frame"), JpegBytes)`. Wrapping a single image in a batch adds 12 bytes and an extra packing step. Waiting for a second frame at 30 fps adds about 33 ms of latency to the first frame.

Batching helps when one frame already has multiple parts. For example, send a `cameraFrame` event with a frame ID and timestamp in the first record and encoded tiles in the remaining records. Agree on the metadata layout and tile order with the receiver. Flush once per frame. The example server above only accepts two-byte sensor records, so give `cameraFrame` its own handler.

For live previews, keep the newest independently decodable frame when the sender falls behind. To bound the local queue, use [TryEmit](#high-rate-events-in-c). For a batch, pack once with `FSIOBinaryBatch::Encode` and pass the resulting bytes as a binary JSON value to `TryEmit`.

#### Limits and wire format

- Each call submits one event with one binary argument. There is no timer or automatic splitting. A successful return means the payload was accepted for sending. The normal offline queue applies and delivery is unconfirmed.
- A batch holds **1 to 1,024 records** and **at most 1,000,000 bytes** including headers. Its size is `8 + 4 × record count + total record bytes`. Respect any smaller server limit. For larger streams, split the data into separate events and include the frame ID, part index and part count for reassembly.
- The payload starts with the ASCII bytes `SIB1` and a little-endian uint32 record count. Each record starts with a little-endian uint32 byte length followed by its bytes. Empty records are valid. Invalid counts, truncated records and trailing data reject the whole batch before the callback runs.

## Alternative Raw C++ Complex message using sio::message

see [sio::message](https://github.com/socketio/socket.io-client-cpp/blob/master/src/sio_message.h) for how to form a raw message. Generally it supports a lot of std:: variants e.g. std::string or more complex messages e.g. [socket.io c++ emit readme](https://github.com/socketio/socket.io-client-cpp#emit-an-event). Note that there are static helper functions attached to the component class to convert from std::string to FString and the reverse.

```c++
static std::string USIOMessageConvert::StdString(FString UEString);

static FString USIOMessageConvert::FStringFromStd(std::string StdString);
```

and assuming 

```c++
FSocketIONative* NativeClient;
```
	
e.g. emitting *{type:"image"}* object

```c++
//create object message
auto message = sio::object_message::create();

//set map property string
message->get_map()["type"] = sio::string_message::create(std::string("image"));

//emit message
NativeClient->EmitRaw(ShareResourceEventName, message);
```

with a callback

```c++
NativeClient->EmitRawWithCallback(FString("myRawMessageEventWithAck"), string_message::create(username), [&](message::list const& msg) {
	//got data, handle it here
});
```


### Receiving Events

To receive events you can bind lambdas which makes things awesomely easy e.g.

#### Binary

```c++
NativeClient->OnBinaryEvent([&](const FString& Name, const TArray<uint8>& Buffer)
		{
			//Do something with your buffer
		}, FString(TEXT("myBinaryReceiveEvent")));
```

#### Complex message using sio::message

See [sio::message](https://github.com/socketio/socket.io-client-cpp/blob/master/src/sio_message.h) or [socket.io c++ readme](https://github.com/socketio/socket.io-client-cpp#emit-an-event) for examples.

e.g. expecting a result {type:"some type"}

```c++
NativeClient->OnRawEvent([&](const FString& Name, const sio::message::ptr& Message)
		{
		        //if you expected an object e.g. {}
			if (Message->get_flag() != sio::message::flag_object)
			{
				UE_LOG(LogTemp, Warning, TEXT("Warning! event did not receive expected Object."));
				return;
			}
			auto MessageMap = Message->get_map();
			
			//use the map to decode an object key e.g. type string
			auto typeMessage = MessageMap["type"];
			if (typeMessage->get_flag() == typeMessage->flag_string)
			{
				FString TypeValue = USocketIOClientComponent::FStringFromStd(typeMessage->get_string());
				
				//do something with your received type value!
			}
			
		}, FString(TEXT("myArbitraryReceiveEvent")));
```

## Http JSON requests

Using e.g. https://gist.github.com/getnamo/ced1e6fbee122b640169f5fb867ed540 server

You can post simple JSON requests using the SIOJRequest (this is the same architecture as [VARest](https://github.com/ufna/VaRest)). 

![Sending a JSON post request](https://i.imgur.com/UOJHcP0.png)

These request functions are available globally.

## Packaging

### C++
Works out of the box.

### Blueprint

#### Marketplace
Works out of the box.

#### Github
If you're using this as a project plugin you will need to convert your blueprint only project to mixed (bp and C++). Just add a new C++ class via Tools-> New C++ class and select anything, e.g. None -> Next -> MyClass and hit CreateClass.

![Converting project to C++](https://github.com/getnamo/SocketIOClient-Unreal/assets/542365/8618a87f-3275-4122-8b1e-2d5fd82f9b2d)

After it processes, your project is now Bp/C++ mixed and building or packaging the project will automatically include any code plugins in your project.

### iOS

If you're using non-ssl connections (which as of 1.0 is all that is supported), then you need to enable ```Allow web connections to non-HTTPS websites```

![IOS platform setting](https://i.imgur.com/J7Xzy2j.png)

Its possible you may also need to convert your IP4 to IP6, see https://github.com/getnamo/SocketIOClient-Unreal/issues/136#issuecomment-515337500

### Android

Minimum/Target SDK 21 or higher is recommended, but not required.


## License

[![license](https://img.shields.io/github/license/getnamo/SocketIOClient-Unreal.svg)](https://github.com/getnamo/SocketIOClient-Unreal/blob/master/LICENSE)
