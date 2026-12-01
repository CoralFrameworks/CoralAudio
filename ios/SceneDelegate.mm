#import "SceneDelegate.h"
#import "ViewController.h"

@implementation SceneDelegate

- (void)scene:(UIScene*)scene
        willConnectToSession:(UISceneSession*)session
                     options:(UISceneConnectionOptions*)connectionOptions {
  (void) session;
  (void) connectionOptions;

  if (![scene isKindOfClass:[UIWindowScene class]]) {
    return;
  }

  UIWindowScene* windowScene = (UIWindowScene*) scene;
  self.window = [[UIWindow alloc] initWithWindowScene:windowScene];
  UINavigationController* navigation =
          [[UINavigationController alloc] initWithRootViewController:[[ViewController alloc] init]];
  self.window.rootViewController = navigation;
  [self.window makeKeyAndVisible];
}

@end
